#include "common/saves.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include <imgui.h>

#include "app/app.h"
#include "app/panel.h"
#include "common/options.h"
#include "common/shell.h"
#include "core/log.h"
#include "kernel/kernel.h"

namespace {

namespace fs = std::filesystem;
using Error = std::error_code;

constexpr size_t kKept = 10;
constexpr uintmax_t kLargest = 256ull << 20;  // of all saves; the Xbox's own disk holds more, but no player of this game
constexpr const wchar_t* kVariable = L"JSF_RESTORE";

std::mutex g_lock;
bool g_own = false;
std::vector<std::string> g_copies;  // newest first
size_t g_picked = 0;
std::string g_note;
std::string g_going_back;           // under the lock, until g_ready
std::atomic<bool> g_ready{false};

fs::path Folder() { return app::ExeDir() / "save_backups"; }
fs::path Saves() { return app::ExeDir() / "hdd" / "E" / "UDATA"; }

// 2026-01-31 18-05-59, and -2 on for more in a second. Nothing else in the folder is touched
bool IsCopy(const std::string& name) {
    static const std::string form = "0000-00-00 00-00-00";
    if (name.size() < form.size() || name.size() > form.size() + 3) return false;
    for (size_t i = 0; i < name.size(); i++) {
        char want = i < form.size() ? form[i] : i == form.size() ? '-' : '0';
        if (want == '0' ? name[i] < '0' || name[i] > '9' : name[i] != want) return false;
    }
    return name.back() != '-';
}

std::vector<std::string> Copies() {
    std::vector<std::string> names;
    Error e;
    for (fs::directory_iterator it(Folder(), e), end; !e && it != end; it.increment(e)) {
        Error e2;
        std::string name = it->path().filename().string();
        if (it->is_directory(e2) && IsCopy(name)) names.push_back(name);
    }
    std::sort(names.rbegin(), names.rend());
    return names;
}

struct File {
    fs::path name;  // from the folder on
    uintmax_t size;
    bool operator==(const File&) const = default;
};

// ordinary files only, in order
bool List(const fs::path& folder, std::vector<File>& files) {
    Error e;
    uintmax_t total = 0;
    for (fs::recursive_directory_iterator it(folder, e), end; !e && it != end; it.increment(e)) {
        if (it->is_symlink(e) || !it->is_regular_file(e)) continue;
        File f{it->path().lexically_relative(folder), it->file_size(e)};
        if (e || (total += f.size) > kLargest) return false;
        files.push_back(std::move(f));
    }
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.name < b.name; });
    return !e;
}

// a save is a folder of its own below the game's
size_t Count(const std::vector<File>& files) {
    std::vector<fs::path> saves;
    for (const File& f : files) {
        if (std::distance(f.name.begin(), f.name.end()) > 2) saves.push_back(f.name.parent_path());
    }
    std::sort(saves.begin(), saves.end());
    return size_t(std::unique(saves.begin(), saves.end()) - saves.begin());
}

bool SameContent(const fs::path& a, const fs::path& b) {
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    if (!fa || !fb) return false;
    return std::equal(std::istreambuf_iterator<char>(fa), {}, std::istreambuf_iterator<char>(fb), {});
}

bool Same(const fs::path& a, const std::vector<File>& in_a, const fs::path& b) {
    std::vector<File> in_b;
    if (!List(b, in_b) || in_a != in_b) return false;
    return std::all_of(in_a.begin(), in_a.end(), [&](const File& f) { return SameContent(a / f.name, b / f.name); });
}

// whole or not at all: the copy gets its name last
bool Copy(const fs::path& from, const std::vector<File>& files, const fs::path& to) {
    fs::path part = to;
    part += ".part";
    Error e;
    fs::remove_all(part, e);
    e.clear();
    fs::create_directories(part, e);
    for (const File& f : files) {
        if (!e) fs::create_directories((part / f.name).parent_path(), e);
        if (!e) fs::copy_file(from / f.name, part / f.name, e);
        if (e) break;
    }
    if (!e) fs::rename(part, to, e);
    if (!e) return true;
    LOGE("saves: copying to %s failed: %s", to.string().c_str(), e.message().c_str());
    Error e2;
    fs::remove_all(part, e2);
    return false;
}

std::string Now() {
    std::time_t t = std::time(nullptr);
    char text[32] = "";
    if (const std::tm* local = std::localtime(&t)) std::strftime(text, sizeof(text), "%Y-%m-%d %H-%M-%S", local);
    return text;
}

// what became of it, for the panel; `kept` is not dropped to make room
std::string BackUp(const std::string& kept = "") {
    std::vector<File> files;
    if (!List(Saves(), files)) {
        Error e;
        if (!fs::exists(Saves(), e)) return "THERE ARE NO SAVES YET";
        LOGE("saves: they cannot be read, or are too large");
        return "THE SAVES CANNOT BE READ";
    }
    size_t count = Count(files);
    if (!count) return "THERE ARE NO SAVES YET";
    std::vector<std::string> copies = Copies();
    if (!copies.empty() && Same(Saves(), files, Folder() / copies.front())) return "THE NEWEST COPY HAS THEM ALREADY";
    std::string name = Now();
    Error e;
    for (int n = 2; n < 10 && fs::exists(Folder() / name, e); n++) name = name.substr(0, 19) + "-" + std::to_string(n);
    if (!IsCopy(name) || !Copy(Saves(), files, Folder() / name)) return "THE COPY FAILED, SEE THE LOG";
    LOGI("saves: copied %zu to save_backups, %s", count, name.c_str());
    copies.insert(copies.begin(), name);
    for (size_t left = copies.size(); left-- > 1 && copies.size() > kKept;) {
        if (copies[left] == kept) continue;
        fs::remove_all(Folder() / copies[left], e);
        copies.erase(copies.begin() + ptrdiff_t(left));
    }
    return "COPIED";
}

// The saves as they were in the copy. Those of now are copied first; they are in place again if anything fails
bool GoBack(const std::string& name) {
    std::vector<File> files;
    fs::path from = Folder() / name, saves = Saves(), fresh = saves, old = saves;
    fresh += ".new";
    old += ".old";
    if (!IsCopy(name) || !List(from, files) || !Count(files)) {
        LOGE("saves: the copy cannot be read");
        return false;
    }
    std::string before = BackUp(name);
    if (before.find("FAILED") != std::string::npos || before.find("CANNOT") != std::string::npos) return false;
    Error e;
    fs::remove_all(fresh, e);
    if (!Copy(from, files, fresh)) return false;
    e.clear();
    fs::remove_all(old, e);
    e.clear();
    if (fs::exists(saves, e)) fs::rename(saves, old, e);
    if (!e) {
        fs::rename(fresh, saves, e);
        Error e2;
        if (e && fs::exists(old, e2)) fs::rename(old, saves, e2);
    }
    if (e) {
        LOGE("saves: going back to %s failed: %s", name.c_str(), e.message().c_str());
        return false;
    }
    fs::remove_all(old, e);
    LOGR("saves: back to those of %s", name.c_str());
    return true;
}

// a run stopped between the two renames
void Mend() {
    fs::path saves = Saves(), old = saves;
    old += ".old";
    Error e;
    if (!fs::exists(saves, e) && fs::exists(old, e)) {
        fs::rename(old, saves, e);
        LOGW("saves: put back after a stopped start%s", e ? ": failed" : "");
    }
}

std::string Label(const std::string& name) {
    std::string text = name;
    for (size_t i : {size_t(13), size_t(16)}) text[i] = ':';
    return text.substr(0, 16) + (name.size() > 19 ? " (" + name.substr(20) + ")" : "");
}

}  // namespace

void saves::Start() {
    wchar_t value[64] = L"";
    GetEnvironmentVariableW(kVariable, value, DWORD(std::size(value)));
    SetEnvironmentVariableW(kVariable, nullptr);
    std::lock_guard lock(g_lock);
    g_own = app::Instance() <= 1;
    if (!g_own) return;
    Mend();
    if (*value) {
        std::string name;
        for (const wchar_t* c = value; *c; c++) name += *c < 128 ? char(*c) : '?';
        g_note = GoBack(name) ? "BACK TO THE SAVES OF " + Label(name) : "GOING BACK FAILED, SEE THE LOG";
    } else if (g_options.save_backups) {
        BackUp();
    }
    g_copies = Copies();
}

void saves::DrawRows() {
    using Clock = std::chrono::steady_clock;
    constexpr std::chrono::seconds kSure{4};
    static Clock::time_point asked;
    std::lock_guard lock(g_lock);
    if (!g_own) return ImGui::TextUnformatted("NOT IN A SECOND COPY OF THE GAME");
    if (app::panel::OptionRow("BACKUP AT STARTUP", g_options.save_backups ? "ON" : "OFF")) {
        g_options.save_backups = !g_options.save_backups;
        app::Save();
    }
    if (app::panel::ButtonRow("BACKUP NOW")) {
        g_note = BackUp();
        g_copies = Copies();
        g_picked = 0;
    }
    if (!g_copies.empty()) {
        g_picked = std::min(g_picked, g_copies.size() - 1);
        int step = app::panel::OptionRow("SAVES OF", Label(g_copies[g_picked]).c_str());
        if (step) {
            g_picked = size_t(app::panel::Wrap(int(g_picked), step, int(g_copies.size())));
            asked = {};
        }
        bool sure = asked != Clock::time_point() && Clock::now() - asked < kSure;
        if (app::panel::ButtonRow("ROLLBACK (STARTS AGAIN)",
                                  sure ? "PRESS AGAIN: WHAT IS NOT SAVED IS LOST" : nullptr)) {
            if (sure) {
                g_going_back = g_copies[g_picked];
                g_ready = true;
            } else {
                asked = Clock::now();
            }
        }
    }
    if (app::panel::ButtonRow("OPEN BACKUP FOLDER")) shell::OpenFolder(Folder());
    if (!g_note.empty()) app::panel::Note(g_note.c_str());
}

void saves::Step() {
    if (!g_ready) return;
    std::wstring name;
    {
        std::lock_guard lock(g_lock);
        name.assign(g_going_back.begin(), g_going_back.end());
    }
    SetEnvironmentVariableW(kVariable, name.c_str());
    LOGR("saves: starting again to go back");
    kernel::Relaunch("JediStarfighter");
}
