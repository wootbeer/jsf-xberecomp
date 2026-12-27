// Steam keeps non-Steam games in userdata/<account>/config/shortcuts.vdf, a binary VDF file: nested maps of typed key
// and value pairs. It reads the file when it starts and writes its own copy back when it exits, so the file is changed
// only while Steam is closed. A shortcut's app ID, which names its artwork in config/grid, is the CRC-32 of its Exe and
// AppName with the top bit set, as Steam works it out for those added through its own menu.
//
// The artwork is made from two pictures of the player's own in the steam folder beside the program (cover.png, wide.png),
// or from one of them; without any Steam shows the name.
#include "common/steam.h"

// clang-format off
#include <windows.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>
// clang-format on

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <imgui.h>

#include "app/app.h"
#include "app/panel.h"
#include "common/png.h"
#include "common/steam_vdf.h"
#include "core/log.h"

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

constexpr const char* kAppName = "Star Wars Jedi Starfighter";
constexpr const wchar_t* kSteamKey = L"Software\\Valve\\Steam";
constexpr int kCloseSeconds = 20;

// 0 a square cover, 1 a wide banner
constexpr const wchar_t* kArtFiles[2] = {L"cover.png", L"wide.png"};
constexpr size_t kMostArtBytes = 16 << 20;
constexpr UINT kMostArtSide = 8192;

struct Piece {
    const char* suffix;
    size_t source;
    UINT w, h;
};
constexpr Piece kPieces[] = {
    {"p", 0, 600, 900},       // the portrait cover
    {"", 1, 920, 430},        // the wide one
    {"_hero", 1, 1920, 620},  // the banner across the game's page
};

enum class State { kIdle, kWorking, kAdded, kFailed };
std::atomic<State> g_state = State::kIdle;
std::mutex g_lock;
std::string g_error;  // under g_lock

std::string Utf8(const std::wstring& w) {
    std::u8string s = fs::path(w).u8string();
    return {s.begin(), s.end()};
}

// ---- Steam

struct Place {
    fs::path root;
    std::vector<fs::path> configs;  // one an account
};

Place Find() {
    Place place;
    wchar_t text[1024];
    DWORD size = sizeof(text);
    if (RegGetValueW(HKEY_CURRENT_USER, kSteamKey, L"SteamPath", RRF_RT_REG_SZ, nullptr, text, &size)) return place;
    place.root = text;
    std::error_code ec;
    for (fs::directory_iterator it(place.root / L"userdata", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry_ec;
        std::wstring name = it->path().filename().wstring();
        bool number = std::all_of(name.begin(), name.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
        // "0" is a placeholder some installs have
        if (number && name != L"0" && it->is_directory(entry_ec)) place.configs.push_back(it->path() / L"config");
    }
    return place;
}

bool Running() {
    DWORD pid = 0, size = sizeof(pid), code = 0;
    std::wstring key = std::wstring(kSteamKey) + L"\\ActiveProcess";
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"pid", RRF_RT_REG_DWORD, nullptr, &pid, &size) || !pid) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    bool running = GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
    CloseHandle(process);
    return running;
}

bool StartedFrom() { return std::getenv("SteamGameId") || std::getenv("SteamAppId"); }

bool Close() {
    ShellExecuteW(nullptr, L"open", L"steam://exit", nullptr, nullptr, SW_SHOWNORMAL);
    for (int i = 0; i < kCloseSeconds * 4; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        if (!Running()) {
            std::this_thread::sleep_for(std::chrono::seconds(2));  // to finish writing its files
            return true;
        }
    }
    return false;
}

// ---- artwork

struct Image {
    UINT w = 0, h = 0;
    std::vector<uint8_t> bgr;
};

Image Decode(IWICImagingFactory* wic, std::string bytes) {
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    Image im;
    if (bytes.empty() || FAILED(wic->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(bytes.data()), DWORD(bytes.size()))) ||
        FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&im.w, &im.h)) || !im.w || !im.h ||
        im.w > kMostArtSide || im.h > kMostArtSide || FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0,
                                     WICBitmapPaletteTypeCustom))) {
        return {};
    }
    im.bgr.resize(size_t(im.w) * im.h * 3);
    if (FAILED(converter->CopyPixels(nullptr, im.w * 3, UINT(im.bgr.size()), im.bgr.data()))) return {};
    return im;
}

// how much of which of n pixels each of to takes: a triangle, as wide as one of the larger pixels
struct Share {
    size_t first = 0;
    std::vector<float> part;
};
std::vector<Share> Shares(UINT n, UINT to) {
    std::vector<Share> shares(to);
    double scale = double(n) / to, reach = std::max(1.0, scale);
    for (UINT i = 0; i < to; i++) {
        double middle = (i + 0.5) * scale - 0.5, sum = 0;
        int lo = std::max(0, int(std::ceil(middle - reach))), hi = std::min(int(n) - 1, int(std::floor(middle + reach)));
        Share& s = shares[i];
        s.first = size_t(lo);
        for (int k = lo; k <= hi; k++) {
            double v = std::max(0.0, 1 - std::abs(k - middle) / reach);
            s.part.push_back(float(v));
            sum += v;
        }
        for (float& v : s.part) v = float(v / sum);
    }
    return shares;
}

Image Scaled(const Image& from, UINT w, UINT h) {
    std::vector<Share> across = Shares(from.w, w), down = Shares(from.h, h);
    std::vector<float> rows(size_t(w) * from.h * 3);
    for (size_t y = 0; y < from.h; y++)
        for (size_t x = 0; x < w; x++)
            for (size_t c = 0; c < 3; c++) {
                float sum = 0;
                for (size_t k = 0; k < across[x].part.size(); k++)
                    sum += across[x].part[k] * from.bgr[(y * from.w + across[x].first + k) * 3 + c];
                rows[(y * w + x) * 3 + c] = sum;
            }
    Image im{w, h, std::vector<uint8_t>(size_t(w) * h * 3)};
    for (size_t y = 0; y < h; y++)
        for (size_t x = 0; x < size_t(w) * 3; x++) {
            float sum = 0;
            for (size_t k = 0; k < down[y].part.size(); k++) sum += down[y].part[k] * rows[(down[y].first + k) * w * 3 + x];
            im.bgr[y * w * 3 + x] = uint8_t(std::clamp(sum + 0.5f, 0.0f, 255.0f));
        }
    return im;
}

// the picture whole in the middle, over a blurred and darker copy that fills the rest
Image Compose(const Image& from, UINT w, UINT h) {
    constexpr UINT kBlur = 24;
    double fill = std::max(double(w) / from.w, double(h) / from.h), fit = std::min(double(w) / from.w, double(h) / from.h);
    UINT fill_w = std::max(w, UINT(from.w * fill + 0.5)), fill_h = std::max(h, UINT(from.h * fill + 0.5));
    UINT fit_w = std::clamp(UINT(from.w * fit + 0.5), 1u, w), fit_h = std::clamp(UINT(from.h * fit + 0.5), 1u, h);
    Image back = Scaled(Scaled(from, std::max(1u, fill_w / kBlur), std::max(1u, fill_h / kBlur)), fill_w, fill_h);
    Image front = Scaled(from, fit_w, fit_h);
    Image out{w, h, std::vector<uint8_t>(size_t(w) * h * 3)};
    size_t left = (fill_w - w) / 2, top = (fill_h - h) / 2;
    for (size_t y = 0; y < h; y++)
        for (size_t x = 0; x < size_t(w) * 3; x++)
            out.bgr[y * w * 3 + x] = uint8_t(back.bgr[(y + top) * fill_w * 3 + left * 3 + x] * 2 / 5);
    left = (w - fit_w) / 2;
    top = (h - fit_h) / 2;
    for (size_t y = 0; y < fit_h; y++)
        std::copy_n(&front.bgr[y * fit_w * 3], size_t(fit_w) * 3, &out.bgr[((y + top) * w + left) * 3]);
    return out;
}

std::string LoadBytes(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    return f ? std::string(std::istreambuf_iterator<char>(f), {}) : std::string();
}

void LoadSources(IWICImagingFactory* wic, Image (&sources)[2]) {
    for (size_t i = 0; i < 2; i++) {
        fs::path own = app::ExeDir() / L"steam" / kArtFiles[i];
        std::error_code ec;
        if (fs::file_size(own, ec) <= kMostArtBytes && !ec) sources[i] = Decode(wic, LoadBytes(own));
    }
    for (size_t i = 0; i < 2; i++)  // one picture does for both
        if (!sources[i].w) sources[i] = sources[1 - i];
}

int SaveArt(Image (&sources)[2], const fs::path& grid, uint32_t id) {
    std::error_code ec;
    fs::create_directories(grid, ec);
    int saved = 0;
    for (const Piece& p : kPieces) {
        if (!sources[p.source].w) continue;
        Image im = Compose(sources[p.source], p.w, p.h);
        saved += SavePng(grid / (std::to_string(id) + p.suffix + ".png"), im.w, im.h, im.bgr);
    }
    return saved;
}

// ---- the shortcut

// "" or what went wrong. The app ID its artwork goes by comes back
std::string AddTo(const fs::path& config, const std::string& exe, const std::string& folder, uint32_t& id) {
    fs::path file = config / L"shortcuts.vdf", fresh = config / L"shortcuts.vdf.jedistarfighter-new";
    std::error_code ec;
    fs::create_directories(config, ec);
    vdf::Node root;
    if (fs::exists(file, ec)) {
        std::string bytes = LoadBytes(file);
        if (!bytes.empty() && !vdf::Read(bytes, root)) return "STEAM'S LIST COULD NOT BE READ, LEFT ALONE";
        if (bytes.empty() && fs::file_size(file, ec)) return "STEAM'S LIST COULD NOT BE READ, LEFT ALONE";
        fs::path backup = config / L"shortcuts.vdf.jedistarfighter-backup";
        if (!CopyFileW(file.c_str(), backup.c_str(), FALSE)) return "CANNOT KEEP A COPY OF STEAM'S LIST";
    }
    id = vdf::AddShortcut(root, kAppName, exe, folder);
    std::string bytes = vdf::Write(root);
    std::ofstream f(fresh, std::ios::binary | std::ios::trunc);
    f.write(bytes.data(), std::streamsize(bytes.size()));
    f.close();
    if (!f || !MoveFileExW(fresh.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return "CANNOT WRITE STEAM'S LIST";
    return {};
}

std::string Add(bool close_first) {
    if (close_first && !Close()) return "STEAM DID NOT CLOSE, CLOSE IT AND TRY AGAIN";
    Place place = Find();
    if (place.configs.empty()) return "NO STEAM ACCOUNT ON THIS COMPUTER";
    wchar_t self[32768];
    DWORD len = GetModuleFileNameW(nullptr, self, DWORD(std::size(self)));
    if (!len || len == std::size(self)) return "CANNOT FIND THIS PROGRAM'S FILE";
    std::string exe = "\"" + Utf8(self) + "\"", folder = exe.substr(0, exe.find_last_of("\\/")) + "\"";

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::string error;
    {
        ComPtr<IWICImagingFactory> wic;
        Image sources[2];
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))))
            LoadSources(wic.Get(), sources);
        for (const fs::path& config : place.configs) {
            uint32_t id = 0;
            std::string wrong = AddTo(config, exe, folder, id);
            if (!wrong.empty()) {
                error = wrong;
                continue;
            }
            int art = wic ? SaveArt(sources, config / L"grid", id) : 0;
            LOGR("steam: added as app %u, %d pictures", id, art);
        }
    }
    if (SUCCEEDED(hr)) CoUninitialize();
    return error;
}

void Run(bool close_first) {
    std::string error;
    try {
        error = Add(close_first);
    } catch (const std::exception& e) {
        LOGW("steam: %s", e.what());
        error = "IT DID NOT WORK, SEE THE LOG";
    }
    if (!error.empty()) LOGW("steam: %s", error.c_str());
    std::lock_guard lock(g_lock);
    g_error = error;
    g_state = error.empty() ? State::kAdded : State::kFailed;
}

}  // namespace

void steam::DrawRows() {
    using Clock = std::chrono::steady_clock;
    constexpr std::chrono::seconds kSure{4};
    static const bool from = StartedFrom(), found = !Find().configs.empty();
    static Clock::time_point asked;
    if (from) return ImGui::TextUnformatted("STARTED FROM STEAM ALREADY");
    if (!found) return ImGui::TextUnformatted("STEAM WAS NOT FOUND ON THIS COMPUTER");
    State state = g_state;
    if (state == State::kWorking) return ImGui::TextUnformatted("ADDING THE GAME");
    if (state == State::kAdded) {
        ImGui::TextUnformatted("ADDED TO YOUR STEAM LIBRARY");
        if (app::panel::ButtonRow("OPEN STEAM")) {
            std::thread([] { ShellExecuteW(nullptr, L"open", L"steam://open/games", nullptr, nullptr, SW_SHOWNORMAL); }).detach();
        }
        return;
    }
    bool sure = asked != Clock::time_point() && Clock::now() - asked < kSure;
    if (app::panel::ButtonRow(sure ? "PRESS AGAIN: THIS CLOSES STEAM FIRST" : "ADD THE GAME TO STEAM")) {
        bool running = Running();
        if (running && !sure) {
            asked = Clock::now();
        } else {
            g_state = State::kWorking;
            std::thread(Run, running).detach();
        }
    }
    if (state == State::kFailed) {
        std::lock_guard lock(g_lock);
        ImGui::TextUnformatted(g_error.c_str());
    }
}
