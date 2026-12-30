#include "common/meter.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>

#include <imgui.h>

#include "app/panel.h"
#include "common/options.h"
#include "core/log.h"

namespace {

using Clock = std::chrono::steady_clock;

constexpr size_t kTimes = 240;       // the graph's width in pictures
constexpr double kWindow = 1.0;      // seconds the numbers are of
constexpr double kLogEvery = 30.0;   // seconds
constexpr float kLongest = 40.0f;    // milliseconds at the graph's top

std::atomic<uint64_t> g_steps{0};

// how long each picture was up, in milliseconds
float g_times[kTimes];
size_t g_next = 0;

struct Numbers {
    double pictures = 0, steps = 0;  // a second
    float longest = 0;               // ms
} g_numbers;

// since the last line in the log
std::vector<float> g_logged;

float Middle(std::vector<float>& v, double part) {
    size_t at = std::min(size_t(double(v.size()) * part), v.size() - 1);
    std::nth_element(v.begin(), v.begin() + ptrdiff_t(at), v.end());
    return v[at];
}

void Count() {
    static Clock::time_point last, since, logged;
    static uint64_t steps = 0, logged_steps = 0;
    static uint32_t pictures = 0;
    static float longest = 0;
    auto now = Clock::now();
    auto seconds = [&](Clock::time_point t) { return std::chrono::duration<double>(now - t).count(); };
    float ms = float(seconds(last) * 1000);
    bool fresh = last == Clock::time_point() || ms > 2000;  // the start, or it was off
    last = now;
    if (fresh) {
        since = logged = now;
        steps = logged_steps = g_steps;
        pictures = 0;
        longest = 0;
        g_logged.clear();
        return;
    }
    g_times[g_next++ % kTimes] = ms;
    pictures++;
    longest = std::max(longest, ms);
    g_logged.push_back(ms);
    if (double s = seconds(since); s >= kWindow) {
        uint64_t n = g_steps;
        g_numbers = {pictures / s, double(n - steps) / s, longest};
        since = now;
        steps = n;
        pictures = 0;
        longest = 0;
    }
    if (double s = seconds(logged); s >= kLogEvery) {
        double rate = double(g_logged.size()) / s;
        float most = *std::max_element(g_logged.begin(), g_logged.end());
        uint64_t n = g_steps;
        LOGI("meter: %.1f pictures a second, the game at %.1f, up for %.1f ms in the middle, 1 in 100 for %.1f or more, longest %.1f, "
             "interpolation %s", rate, double(n - logged_steps) / s, Middle(g_logged, 0.5), Middle(g_logged, 0.99), most,
             g_options.interpolation ? "on" : "off");
        logged = now;
        logged_steps = n;
        g_logged.clear();
    }
}

}  // namespace

void meter::Step() { g_steps++; }

void meter::Draw() {
    if (!g_options.frame_meter) return;
    Count();
    char text[80];
    if (g_options.frame_meter == 3) std::snprintf(text, sizeof(text), "%.0f FPS", g_numbers.pictures);
    else std::snprintf(text, sizeof(text), "%.0f FPS   GAME %.0f   SLOWEST %.1f MS", g_numbers.pictures, g_numbers.steps,
                       g_numbers.longest);
    const app::panel::Colors& colors = app::panel::GetColors();
    float em = ImGui::GetFontSize(), pad = em * 0.4f, graph = g_options.frame_meter == 2 ? em * 3 : 0;
    ImVec2 size = ImGui::CalcTextSize(text);
    float w = std::max(size.x, graph ? em * 16 : 0.0f) + pad * 2, h = size.y + pad * 2 + graph;
    ImVec2 at(0, 0);
    ImDrawList* list = ImGui::GetBackgroundDrawList();  // under the panel
    list->AddRectFilled(at, ImVec2(at.x + w, at.y + h), ImGui::ColorConvertFloat4ToU32(ImVec4(0, 0, 0, 0.6f)));
    list->AddText(ImVec2(at.x + pad, at.y + pad), ImGui::ColorConvertFloat4ToU32(colors.heading), text);
    if (!graph) return;
    float bar = (w - pad * 2) / float(kTimes), foot = at.y + h - pad;
    ImU32 colour = ImGui::ColorConvertFloat4ToU32(colors.text);
    for (size_t i = 0; i < kTimes; i++) {
        float ms = std::min(g_times[(g_next + i) % kTimes], kLongest), x = at.x + pad + bar * float(i);
        list->AddRectFilled(ImVec2(x, foot - (graph - pad) * ms / kLongest), ImVec2(x + std::max(bar, 1.0f), foot), colour);
    }
}
