#pragma once
#include <filesystem>

// Explorer, on a thread of its own: the renderer's must not wait for it.
namespace shell {
void OpenFolder(const std::filesystem::path& folder);  // made when missing
void ShowFile(const std::filesystem::path& file);      // picked out among the others
}
