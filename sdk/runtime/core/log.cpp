#include "core/log.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace logx {

static std::mutex g_mutex;
static FILE* g_file = nullptr;
static std::string g_path;
static auto g_start = std::chrono::steady_clock::now();

constexpr int kKeep = 30;

// the run number of prefix_NNN.log, 0 for another name
static int RunNumber(const fs::path& file, const std::string& prefix) {
    std::string name = file.filename().string();
    if (file.extension() != ".log" || name.size() <= prefix.size() + 1 || name.compare(0, prefix.size() + 1, prefix + "_"))
        return 0;
    return std::atoi(name.c_str() + prefix.size() + 1);
}

void Init(const std::string& dir, const std::string& prefix, bool append) {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (!kVerbose) {
        g_path = (fs::path(dir) / (prefix + ".log")).string();
        g_file = std::fopen(g_path.c_str(), append ? "a" : "w");
        return;
    }
    std::vector<std::pair<int, fs::path>> runs;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (int n = RunNumber(e.path(), prefix)) runs.emplace_back(n, e.path());
    std::sort(runs.begin(), runs.end());
    for (size_t i = 0; i + kKeep <= runs.size(); i++) fs::remove(runs[i].second, ec);
    char name[256];
    std::snprintf(name, sizeof(name), "%s_%03d.log", prefix.c_str(), runs.empty() ? 1 : runs.back().first + 1);
    g_path = (fs::path(dir) / name).string();
    g_file = std::fopen(g_path.c_str(), "w");
}

const std::string& Path() { return g_path; }

static bool Digit(char c) { return c >= '0' && c <= '9'; }

// the length of an IPv4 address at the start of s, 0 for something else
static size_t AddressLength(const char* s) {
    size_t n = 0;
    for (int part = 0; part < 4; part++) {
        if (part && s[n++] != '.') return 0;
        int value = 0, digits = 0;
        for (; Digit(s[n]) && digits < 4; n++, digits++) value = value * 10 + (s[n] - '0');
        if (!digits || digits > 3 || value > 255) return 0;
    }
    return Digit(s[n]) || (s[n] == '.' && Digit(s[n + 1])) ? 0 : n;
}

std::string Private(std::string s) {
    auto slash = [](char c) { return c == '\\' || c == '/'; };
    for (size_t i = 0; i < s.size(); i++) {
        if (slash(s[i])) {
            for (const char* folder : {"users", "home"}) {
                size_t n = std::strlen(folder), at = i + 1 + n;
                if (_strnicmp(s.c_str() + i + 1, folder, n) || !slash(s.c_str()[at])) continue;
                while (at < s.size() && slash(s[at])) at++;  // escaped ones are double
                size_t end = at;
                while (end < s.size() && !slash(s[end]) && !std::strchr("\"'\r\n", s[end])) end++;
                s.replace(at, end - at, "...");
                i = at + 2;
                break;
            }
        } else if (Digit(s[i]) && (!i || (!Digit(s[i - 1]) && s[i - 1] != '.'))) {
            if (size_t n = AddressLength(s.c_str() + i)) s.replace(i, n, "(address)");
        }
    }
    return s;
}

void Write(Level lv, const char* fmt, ...) {
    // XBE_VERBOSE set: a release build writes Info and Warn lines too (bring-up without a debug build)
    static const bool verbose = std::getenv("XBE_VERBOSE") != nullptr;
    if (!kVerbose && lv < Level::Error && !(verbose && lv >= Level::Info)) return;
    char msg[4096];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    const std::string text = Private(msg);
    double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
    static const char* names[] = {"debug", "info", "warn", "error", "info"};
    auto tid = std::hash<std::thread::id>()(std::this_thread::get_id()) & 0xFFFF;
    std::lock_guard<std::mutex> lock(g_mutex);
    char line[4300];
    int n = kVerbose ? std::snprintf(line, sizeof(line), "[%9.3f] [%s] [t%04zx] %s\n", t, names[int(lv)], size_t(tid), text.c_str())
                     : std::snprintf(line, sizeof(line), "[%9.3f] %s%s\n", t, lv == Level::Error ? "error: " : "", text.c_str());
    n = std::min(n, int(sizeof(line)) - 1);
    if (g_file) {
        std::fwrite(line, 1, size_t(n), g_file);
        if (lv >= Level::Warn) std::fflush(g_file);
    }
    std::fwrite(line, 1, size_t(n), stderr);
}

void Flush() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_file) std::fflush(g_file);
}

}  // namespace logx
