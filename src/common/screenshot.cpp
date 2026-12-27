#include "common/screenshot.h"

// clang-format off
#include <windows.h>
#include <objbase.h>
// clang-format on

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include "app/app.h"
#include "app/panel.h"
#include "common/png.h"
#include "core/log.h"

namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;

constexpr const char* kCopyHlsl = R"(
Texture2D img : register(t0);
SamplerState linear_s : register(s0);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 psmain(O i) : SV_Target { return float4(img.SampleLevel(linear_s, i.uv, 0).rgb, 1); }
)";

std::atomic<bool> g_asked{false};
gpu::Picture* g_out = nullptr;  // the render thread's

std::mutex g_lock;
std::string g_said;
Clock::time_point g_said_at;

void Say(const std::string& text) {
    std::lock_guard lock(g_lock);
    g_said = text;
    g_said_at = Clock::now();
}

fs::path FreeName(const fs::path& folder) {
    std::time_t now = std::time(nullptr);
    std::tm t{};
    localtime_s(&t, &now);
    char stamp[40];
    std::strftime(stamp, sizeof(stamp), "jedistarfighter_%Y%m%d_%H%M%S", &t);
    fs::path path = folder / (std::string(stamp) + ".png");
    std::error_code ec;
    for (int n = 2; fs::exists(path, ec); n++) path = folder / (std::string(stamp) + "_" + std::to_string(n) + ".png");
    return path;
}

// on a thread of its own
void Write(uint32_t w, uint32_t h, std::vector<uint8_t> px) {
    for (size_t i = 0; i < size_t(w) * h; i++)
        for (size_t c = 0; c < 3; c++) px[i * 3 + c] = px[i * 4 + c];
    px.resize(size_t(w) * h * 3);
    fs::path folder = app::ExeDir() / L"screenshots";
    std::error_code ec;
    fs::create_directories(folder, ec);
    bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    {
        static std::mutex one;
        std::lock_guard lock(one);  // two in one second must not take the same name
        fs::path path = FreeName(folder);
        if (SavePng(path, w, h, px)) {
            Say("SAVED: SCREENSHOTS\\" + path.filename().string());
        } else {
            LOGE("screenshot: writing it failed");
            Say("THE SCREENSHOT COULD NOT BE SAVED");
        }
    }
    if (com) CoUninitialize();
}

}  // namespace

bool screenshot::Key(uint32_t msg, uintptr_t wp, intptr_t lp) {
    if (msg != WM_KEYDOWN || wp != VK_F2) return false;
    if (!(lp & (1 << 30))) g_asked = true;  // not held
    return true;
}

bool screenshot::Wanted() { return g_asked; }

void screenshot::Reset() { g_out = nullptr; }

void screenshot::Shown(gpu::RenderContext& ctx, gpu::Picture& p) {
    if (!g_asked.exchange(false)) return;
    uint32_t h = std::max(p.h, 1u), w = std::max(uint32_t(std::lround(float(h) * app::FrameAspect())), 1u);
    if (g_out && (g_out->w != w || g_out->h != h)) {
        ctx.ReleasePicture(g_out);
        g_out = nullptr;
    }
    if (!g_out) g_out = ctx.MakePicture(w, h, DXGI_FORMAT_B8G8R8A8_UNORM);
    std::vector<uint8_t> px;
    if (!g_out || !ctx.RunPass({.hlsl = kCopyHlsl, .in = {&p}}, *g_out) || !ctx.ReadPixels(*g_out, px)) {
        LOGE("screenshot: reading a picture of %ux%u failed", w, h);
        return Say("THE SCREENSHOT COULD NOT BE SAVED");
    }
    std::thread(Write, w, h, std::move(px)).detach();
}

void screenshot::Draw() {
    std::string said;
    {
        std::lock_guard lock(g_lock);
        if (Clock::now() - g_said_at < std::chrono::seconds(3)) said = g_said;
    }
    if (said.empty()) return;
    const app::panel::Colors& colors = app::panel::GetColors();
    float pad = ImGui::GetFontSize() * 0.4f;
    ImVec2 size = ImGui::CalcTextSize(said.c_str()), screen = ImGui::GetMainViewport()->Size;
    ImVec2 at((screen.x - size.x) / 2 - pad, screen.y - size.y - pad * 4);
    ImDrawList* list = ImGui::GetBackgroundDrawList();
    list->AddRectFilled(at, ImVec2(at.x + size.x + pad * 2, at.y + size.y + pad * 2),
                        ImGui::ColorConvertFloat4ToU32(ImVec4(0, 0, 0, 0.6f)));
    list->AddText(ImVec2(at.x + pad, at.y + pad), ImGui::ColorConvertFloat4ToU32(colors.heading), said.c_str());
}
