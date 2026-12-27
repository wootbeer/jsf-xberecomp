#include "common/shell.h"

#include <windows.h>

#include <shellapi.h>

#include <string>
#include <system_error>
#include <thread>

namespace fs = std::filesystem;

void shell::OpenFolder(const fs::path& folder) {
    std::thread([folder] {
        std::error_code ec;
        fs::create_directories(folder, ec);
        ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }).detach();
}

void shell::ShowFile(const fs::path& file) {
    std::thread([file] {
        std::error_code ec;
        std::wstring pick = L"/select,\"" + fs::absolute(file, ec).wstring() + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", pick.c_str(), nullptr, SW_SHOWNORMAL);
    }).detach();
}
