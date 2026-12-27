// The keyboard and the mouse as a controller, and the bindings. Keys go by their place on the keyboard, so WASD is the
// same four on any layout.
#include "common/controls.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <imgui.h>
#include <toml++/toml.hpp>

#include "app/app.h"
#include "app/panel.h"
#include "common/options.h"
#include "common/screenshot.h"
#include "core/log.h"

namespace {

using namespace app;
using Clock = std::chrono::steady_clock;

// a key's scan code, with kExtended for those Windows marks so; a mouse button is kMouse and its number
constexpr int kExtended = 0x100;
constexpr int kMouse = 0x200;  // + 1 left, 2 right, 3 middle, 4 and 5 the side buttons
constexpr int kCodes = kMouse + 6;

constexpr int kDigital = 8;   // the pad's digital buttons in the order of its bits, then its analog ones
constexpr int kButtons = 16;
constexpr int kInputs = kButtons + 8;  // then the sticks' directions
constexpr int kNone = -1;

struct Binding {
    int key = 0;  // 0 none
    int key2 = 0;
    int pad = kNone;  // a button of the controller, by the same numbers
};

struct Input {
    const char* name;
    const char* setting;
    Binding standard;
};

constexpr Input kInput[kInputs] = {
    {"D-PAD UP", "up", {0x48, 0, 0}},
    {"D-PAD DOWN", "down", {0x50, 0, 1}},
    {"D-PAD LEFT", "left", {0x4B, 0, 2}},
    {"D-PAD RIGHT", "right", {0x4D, 0, 3}},
    {"START", "start", {0x1C, 0, 4}},
    {"BACK", "back", {0x0F, 0, 5}},
    {"LEFT STICK CLICK", "left_click", {0, 0, 6}},
    {"RIGHT STICK CLICK", "right_click", {0, 0, 7}},
    {"A", "a", {0x39, kMouse + 1, 8}},
    {"B", "b", {0x2A, kMouse + 2, 9}},
    {"X", "x", {0x21, 0, 10}},
    {"Y", "y", {0x13, 0, 11}},
    {"BLACK", "black", {0x2E, 0, 12}},
    {"WHITE", "white", {0x2C, 0, 13}},
    {"LEFT TRIGGER", "left_trigger", {0x10, 0, 14}},
    {"RIGHT TRIGGER", "right_trigger", {0x12, 0, 15}},
    {"LEFT STICK UP", "left_stick_up", {0x11, 0x48 | kExtended, kNone}},
    {"LEFT STICK DOWN", "left_stick_down", {0x1F, 0x50 | kExtended, kNone}},
    {"LEFT STICK LEFT", "left_stick_left", {0x1E, 0x4B | kExtended, kNone}},
    {"LEFT STICK RIGHT", "left_stick_right", {0x20, 0x4D | kExtended, kNone}},
    {"RIGHT STICK UP", "right_stick_up", {0x17, 0, kNone}},
    {"RIGHT STICK DOWN", "right_stick_down", {0x25, 0, kNone}},
    {"RIGHT STICK LEFT", "right_stick_left", {0x24, 0, kNone}},
    {"RIGHT STICK RIGHT", "right_stick_right", {0x26, 0, kNone}},
};
// the rows' order on the panel
constexpr int kRowOrder[kInputs] = {8, 9, 10, 11, 12, 13, 14, 15, 4, 5, 16, 17, 18, 19, 20, 21, 22, 23, 0, 1, 2, 3, 6, 7};
constexpr const char* kPadNames[kButtons] = {"D-PAD UP", "D-PAD DOWN", "D-PAD LEFT", "D-PAD RIGHT", "START", "BACK",
                                             "LS CLICK", "RS CLICK",   "A",          "B",           "X",     "Y",
                                             "RB",       "LB",         "LT",         "RT"};

std::array<Binding, kInputs> Standard() {
    std::array<Binding, kInputs> all;
    for (int i = 0; i < kInputs; i++) all[size_t(i)] = kInput[i].standard;
    return all;
}

// g_lock: the bindings and the one being chosen
std::mutex g_lock;
std::array<Binding, kInputs> g_bindings = Standard();

enum class Slot { Key, Key2, Pad };
struct Choosing {
    int input = kNone;
    Slot slot = Slot::Key;
    uint32_t released = 0;    // by port, a bit: its controller's buttons were all let go since the row was picked
    Clock::time_point until;  // given up then
    Clock::time_point quiet;  // the panel takes no keys until then, so the press chosen does nothing else
} g_choosing;

std::array<std::atomic<bool>, kCodes> g_held{};  // keys and mouse buttons
HWND g_window = nullptr;

// Mouse. The game has it while its window is in front, the panel closed and the mouse steering

std::atomic<bool> g_captured{false};
std::atomic<bool> g_buttons_count{false};  // not the click that brought the window to the front
std::atomic<int> g_dx{0}, g_dy{0};
std::atomic<float> g_frame_x{0}, g_frame_y{0};

constexpr UINT_PTR kPointerTimer = 0x4A53;

bool WantsMouse() {
    return g_options.mouse_steers && g_options.keyboard_player != 0 && !panel::IsOpen() &&
           GetForegroundWindow() == g_window && !IsIconic(g_window);
}

void ClipToWindow() {
    RECT r;
    GetClientRect(g_window, &r);
    MapWindowPoints(g_window, nullptr, reinterpret_cast<POINT*>(&r), 2);
    ClipCursor(&r);
}

// The mouse pointer over the picture, when the mouse is not the game's
POINT g_pointer{};
Clock::time_point g_pointer_moved{};

// window thread. Moved: Windows asks for the pointer again
bool HidesPointer() {
    if (g_options.pointer == 2 || panel::IsOpen() || GetForegroundWindow() != g_window) return false;
    constexpr std::chrono::milliseconds kStill{1500};
    POINT at{};
    GetCursorPos(&at);
    if (at.x != g_pointer.x || at.y != g_pointer.y) {
        g_pointer = at;
        g_pointer_moved = Clock::now();
    }
    if (g_options.pointer == 0 && Clock::now() - g_pointer_moved < kStill) return false;
    POINT in = at;
    RECT r;
    return WindowFromPoint(at) == g_window && ScreenToClient(g_window, &in) && GetClientRect(g_window, &r) && PtInRect(&r, in);
}

// window thread
void UpdateCapture() {
    bool want = g_window && WantsMouse();
    if (want == g_captured) return;
    g_captured = want;
    g_dx = 0;
    g_dy = 0;
    g_buttons_count = false;
    if (want) {
        ClipToWindow();
        SetCursor(nullptr);
    } else {
        ClipCursor(nullptr);
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    }
}

void MouseMoved(LPARAM lp) {
    RAWINPUT raw;
    UINT size = sizeof(raw);
    if (GetRawInputData(HRAWINPUT(lp), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return;
    if (raw.header.dwType != RIM_TYPEMOUSE || (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) || !g_captured) return;
    g_dx += raw.data.mouse.lLastX;
    g_dy += raw.data.mouse.lLastY;
}

// the mouse button a message is about, 0 for none
int MouseButton(uint32_t msg, uintptr_t wp, bool& down) {
    switch (msg) {
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: down = true; return 1;
        case WM_LBUTTONUP: return 1;
        case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: down = true; return 2;
        case WM_RBUTTONUP: return 2;
        case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: down = true; return 3;
        case WM_MBUTTONUP: return 3;
        case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: down = true; return HIWORD(wp) == XBUTTON1 ? 4 : 5;
        case WM_XBUTTONUP: return HIWORD(wp) == XBUTTON1 ? 4 : 5;
        default: return 0;
    }
}

bool IsKey(uint32_t msg) {
    return msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP;
}

int KeyCode(intptr_t lp) { return int(HIWORD(lp) & 0xFF) | (HIWORD(lp) & KF_EXTENDED ? kExtended : 0); }

// Choosing a binding

void Choose(int input, Slot slot) {
    std::lock_guard lock(g_lock);
    g_choosing = {input, slot, 0, Clock::now() + std::chrono::seconds(8), {}};
}

// g_lock held
void EndChoosing() {
    g_choosing.input = kNone;
    g_choosing.quiet = Clock::now() + std::chrono::milliseconds(300);
}

// a key or a mouse button while one is being chosen: true when it was taken
bool ChooseKey(int code, uintptr_t vk) {
    bool changed = false;
    {
        std::lock_guard lock(g_lock);
        if (g_choosing.input == kNone) return false;
        if (vk == VK_F2 || vk == VK_F3 || vk == VK_F4 || vk == VK_F10) return true;  // have their own uses
        Binding& b = g_bindings[size_t(g_choosing.input)];
        bool clear = vk == VK_DELETE;
        if (vk != VK_ESCAPE) {
            if (g_choosing.slot == Slot::Pad) {
                if (!clear) return true;  // waits for the controller
                b.pad = kNone;
            } else {
                (g_choosing.slot == Slot::Key ? b.key : b.key2) = clear ? 0 : code;
            }
            changed = true;
        }
        EndChoosing();
    }
    if (changed) app::Save();
    return true;
}

int PadLevel(const input::Pad& pad, int button) {
    if (button < 0 || button >= kButtons) return 0;
    if (button < kDigital) return pad.buttons >> button & 1 ? 255 : 0;
    return pad.analog[button - kDigital];
}

void ChoosePad(int port, const input::Pad& pad) {
    int pressed = kNone;
    for (int i = 0; i < kButtons && pressed == kNone; i++) {
        if (PadLevel(pad, i) > 128) pressed = i;
    }
    {
        std::lock_guard lock(g_lock);
        if (g_choosing.input == kNone || g_choosing.slot != Slot::Pad) return;
        if (pressed == kNone) g_choosing.released |= 1u << port;
        if (pressed == kNone || !(g_choosing.released >> port & 1)) return;
        g_bindings[size_t(g_choosing.input)].pad = pressed;
        EndChoosing();
    }
    app::Save();
}

// The pad the game gets

void Merge(input::Pad& to, const input::Pad& from) {
    to.connected |= from.connected;
    to.buttons |= from.buttons;
    for (int i = 0; i < 8; i++) to.analog[i] = std::max(to.analog[i], from.analog[i]);
    auto further = [](int16_t& a, int16_t b) {
        if (std::abs(int(b)) > std::abs(int(a))) a = b;
    };
    further(to.lx, from.lx);
    further(to.ly, from.ly);
    further(to.rx, from.rx);
    further(to.ry, from.ry);
}

// For a stick that no longer rests in the middle: its first part does nothing, what is left goes on to the edge
void LeaveOutRest(int16_t& x, int16_t& y) {
    float dead = float(std::min(g_options.stick_dead, 50u)) / 100;
    float push = std::hypot(float(x), float(y)) / 32767;
    if (dead == 0 || push == 0) return;
    float scale = push <= dead ? 0 : std::min((push - dead) / (1 - dead), push) / push;
    x = int16_t(float(x) * scale);
    y = int16_t(float(y) * scale);
}
void LeaveOutRest(input::Pad& pad) {
    LeaveOutRest(pad.lx, pad.ly);
    LeaveOutRest(pad.rx, pad.ry);
}

bool Held(int code) {
    if (code <= 0 || code >= kCodes) return false;
    if (code >= kMouse && !(g_captured && g_buttons_count)) return false;
    return g_held[size_t(code)];
}

int16_t Clamp16(float v) { return int16_t(std::clamp(v, -32768.0f, 32767.0f)); }

void Bind(input::Pad& pad, bool keyboard) {
    std::array<Binding, kInputs> bindings;
    {
        std::lock_guard lock(g_lock);
        bindings = g_bindings;
    }
    input::Pad from = pad;
    pad.buttons = 0;
    std::array<int, kInputs> level;
    for (int i = 0; i < kInputs; i++) {
        const Binding& b = bindings[size_t(i)];
        level[size_t(i)] = keyboard && (Held(b.key) || Held(b.key2)) ? 255 : PadLevel(from, b.pad);
    }
    for (int i = 0; i < kDigital; i++) pad.buttons |= uint16_t((level[size_t(i)] > 128) << i);
    for (int i = 0; i < 8; i++) pad.analog[i] = uint8_t(level[size_t(kDigital + i)]);
    // a held direction wins over the stick
    auto direction = [&](int more, int less, int16_t& axis) {
        int d = (level[size_t(kButtons + more)] > 128) - (level[size_t(kButtons + less)] > 128);
        if (d) axis = int16_t(d * 32767);
    };
    direction(0, 1, pad.ly);
    direction(3, 2, pad.lx);
    direction(4, 5, pad.ry);
    direction(7, 6, pad.rx);
}

// full over at 15 a frame at 100 percent
void SteerByMouse(input::Pad& pad) {
    float k = float(std::clamp(g_options.mouse_speed, 10u, 400u)) / 100.0f * (32767.0f / 15.0f);
    float x = g_frame_x, y = g_frame_y;
    if (x != 0) pad.lx = Clamp16(x * k);
    if (y != 0) pad.ly = Clamp16(-y * k);
}

// The panel's tab

constexpr const char* kPlayers[] = {"NOBODY", "PLAYER 1", "PLAYER 2", "PLAYER 3", "PLAYER 4"};
constexpr const char* kPads[] = {"A PLAYER EACH", "ALL PLAYER 1"};
constexpr const char* kSteers[] = {"DOES NOTHING", "STEERS"};
constexpr const char* kPointer[] = {"HIDES WHEN STILL", "HIDDEN", "SHOWN"};

std::string KeyName(int code) {
    constexpr const char* kMouseNames[] = {"", "LEFT MOUSE", "RIGHT MOUSE", "MIDDLE MOUSE", "MOUSE 4", "MOUSE 5"};
    if (code <= 0 || code >= kCodes) return "-";
    if (code >= kMouse) return kMouseNames[code - kMouse];
    wchar_t wide[64];
    int n = GetKeyNameTextW(LONG(code & 0x1FF) << 16, wide, int(std::size(wide)));
    std::string name;
    for (int i = 0; i < n; i++) {
        if (wide[i] < 32 || wide[i] > 126) return "KEY " + std::to_string(code);  // not in the panel's font
        name += char(wide[i] >= 'a' && wide[i] <= 'z' ? wide[i] - 32 : wide[i]);
    }
    return name.empty() ? "KEY " + std::to_string(code) : name;
}

int Row(const char* label, const char* const* names, int count, int value) {
    value = std::clamp(value, 0, count - 1);
    int step = panel::OptionRow(label, names[value]);
    if (step) value = panel::Wrap(value, step, count);
    return value;
}

template <size_t N, class T>
void Choice(const char* label, const char* const (&names)[N], T& value) {
    int now = Row(label, names, int(N), int(value));
    if (now == int(value)) return;
    value = T(now);
    app::Save();
}

void DrawBinding(int i, const Binding& b) {
    float em = ImGui::GetFontSize(), width = em * 10.5f, gap = ImGui::GetStyle().ItemSpacing.x;
    float x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - width * 3 - gap * 2;
    ImGui::PushID(i);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(kInput[i].name);
    const std::string names[] = {KeyName(b.key), KeyName(b.key2), b.pad == kNone ? "-" : kPadNames[b.pad]};
    for (int s = 0; s < 3; s++) {
        ImGui::SameLine(x + (width + gap) * float(s));
        ImGui::PushID(s);
        if (ImGui::Button(names[s].c_str(), ImVec2(width, 0))) Choose(i, Slot(s));
        ImGui::PopID();
    }
    ImGui::PopID();
}

void DrawChoosing() {
    Choosing c;
    {
        std::lock_guard lock(g_lock);
        if (g_choosing.input != kNone && Clock::now() > g_choosing.until) EndChoosing();
        c = g_choosing;
    }
    // the press that is chosen must not also move about the panel
    constexpr ImGuiConfigFlags kNav = ImGuiConfigFlags_NavEnableKeyboard;
    ImGuiIO& io = ImGui::GetIO();
    bool waiting = c.input != kNone;
    bool quiet = waiting || Clock::now() < c.quiet;
    panel::LeaveController(quiet);
    if (quiet) io.ConfigFlags &= ~kNav;
    else io.ConfigFlags |= kNav;
    if (waiting && !ImGui::IsPopupOpen("##choosing")) ImGui::OpenPopup("##choosing");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, panel::GetColors().background);
    bool shown =
        ImGui::BeginPopupModal("##choosing", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleColor(2);
    if (!shown) return;
    if (!waiting) {
        ImGui::CloseCurrentPopup();
    } else {
        ImGui::Text("%s: PRESS A %s", kInput[c.input].name, c.slot == Slot::Pad ? "CONTROLLER BUTTON" : "KEY OR MOUSE BUTTON");
        ImGui::TextUnformatted("DELETE: NONE   ESCAPE: AS IT WAS");
    }
    ImGui::EndPopup();
}

void DrawTab() {
    panel::Section("MOUSE");
    Choice("MOUSE", kSteers, g_options.mouse_steers);
    uint32_t speed = std::clamp(g_options.mouse_speed, 10u, 400u);
    if (int step = panel::OptionRow("MOUSE SPEED", (std::to_string(speed) + "%").c_str())) {
        g_options.mouse_speed = uint32_t(panel::StepRange(int(speed), 10, 400, 10, step));
        app::Save();
    }
    Choice("POINTER OVER THE GAME", kPointer, g_options.pointer);
    panel::Section("CONTROLLER");
    uint32_t dead = std::min(g_options.stick_dead, 50u);
    if (int step = panel::OptionRow("STICK DEAD ZONE", dead ? (std::to_string(dead) + "%").c_str() : "THE GAME'S OWN")) {
        g_options.stick_dead = uint32_t(panel::StepRange(int(dead), 0, 50, 5, step));
        app::Save();
    }
    if (uint32_t now = std::min(g_options.vibration, 100u);
        int step = panel::OptionRow("VIBRATION", (std::to_string(now) + "%").c_str())) {
        g_options.vibration = uint32_t(panel::StepRange(int(now), 0, 100, 10, step));
        app::Save();
    }
    panel::Section("PLAYERS");
    Choice("KEYBOARD AND MOUSE", kPlayers, g_options.keyboard_player);
    Choice("CONTROLLERS", kPads, g_options.all_pads_first);
    panel::Section("BUTTONS: KEY, SECOND KEY, CONTROLLER");
    std::array<Binding, kInputs> bindings;
    {
        std::lock_guard lock(g_lock);
        bindings = g_bindings;
    }
    for (int i : kRowOrder) DrawBinding(i, bindings[size_t(i)]);
    DrawChoosing();
}

void RestoreTab() {
    const Options d;
    g_options.keyboard_player = d.keyboard_player;
    g_options.all_pads_first = d.all_pads_first;
    g_options.mouse_steers = d.mouse_steers;
    g_options.mouse_speed = d.mouse_speed;
    g_options.pointer = d.pointer;
    g_options.stick_dead = d.stick_dead;
    g_options.vibration = d.vibration;
    {
        std::lock_guard lock(g_lock);
        g_bindings = Standard();
    }
    app::Save();
}

}  // namespace

// one array for each input: key, second key, the controller's button
void controls::Load(const void* table) {
    const auto& t = *static_cast<const toml::table*>(table);
    std::lock_guard lock(g_lock);
    for (int i = 0; i < kInputs; i++) {
        auto saved = t["controls"][kInput[i].setting];
        if (!saved.is_array()) continue;
        Binding& b = g_bindings[size_t(i)];
        auto read = [&](size_t at, int& value, int lo, int hi) {
            int64_t v = saved[at].value_or(int64_t(value));
            if (v >= lo && v < hi) value = int(v);
        };
        read(0, b.key, 0, kCodes);
        read(1, b.key2, 0, kCodes);
        read(2, b.pad, kNone, kButtons);
    }
}

void controls::Save(void* table) {
    toml::table all;
    {
        std::lock_guard lock(g_lock);
        for (int i = 0; i < kInputs; i++) {
            const Binding& b = g_bindings[size_t(i)];
            all.insert_or_assign(kInput[i].setting, toml::array{int64_t(b.key), int64_t(b.key2), int64_t(b.pad)});
        }
    }
    static_cast<toml::table*>(table)->insert_or_assign("controls", std::move(all));
}

void controls::Window(void* hwnd) {
    g_window = HWND(hwnd);
    RAWINPUTDEVICE mouse{0x01, 0x02, 0, g_window};  // generic desktop, mouse
    if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse))) LOGE("controls: no mouse motion, error %lu", GetLastError());
    SetTimer(g_window, kPointerTimer, 250, nullptr);
}

bool controls::Message(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result) {
    bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    int code = IsKey(msg) ? KeyCode(lp) : 0;
    if (int button = MouseButton(msg, wp, down)) code = kMouse + button;
    if (code) {
        if (down && ChooseKey(code, IsKey(msg) ? wp : 0)) {
            *result = 0;
            return true;
        }
        g_held[size_t(code)] = down;
    } else if (msg == WM_INPUT) {
        MouseMoved(lp);
    } else if (msg == WM_KILLFOCUS) {
        for (auto& held : g_held) held = false;
    } else if (msg == WM_SYSCOMMAND && (wp & 0xFFF0) == SC_KEYMENU) {
        *result = 0;  // Alt can be a button: it opens no menu, which would stop the window
        return true;
    } else if (g_captured && (msg == WM_SIZE || msg == WM_MOVE || msg == WM_DISPLAYCHANGE)) {
        ClipToWindow();
    }
    bool taken = panel::Message(hwnd, msg, wp, lp, result);
    if (!taken && screenshot::Key(msg, wp, lp)) {
        *result = 0;
        taken = true;
    }
    UpdateCapture();
    if (g_captured && !g_buttons_count) {
        bool any = false;
        for (int i = 1; i <= 5; i++) any |= g_held[size_t(kMouse + i)];
        g_buttons_count = !any;
    }
    if (msg == WM_TIMER && wp == kPointerTimer) {
        if (!g_captured && HidesPointer()) SetCursor(nullptr);
        *result = 0;
        return true;
    }
    if (!taken && msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT && (g_captured || HidesPointer())) {
        SetCursor(nullptr);
        *result = 1;
        return true;
    }
    return taken;
}

void controls::Pad(int port, input::Pad& pad) {
    ChoosePad(port, pad);
    if (g_options.all_pads_first) {
        if (port == 0) {
            for (int p = 1; p < 4; p++) Merge(pad, input::Read(p));
        } else {
            pad = {};
        }
    }
    LeaveOutRest(pad);
    bool keyboard = g_options.keyboard_player == uint32_t(port + 1);
    pad.connected |= keyboard;
    if (!panel::IsOpen()) {
        Bind(pad, keyboard);
        if (keyboard && g_captured && g_options.mouse_steers) SteerByMouse(pad);
    }
    panel::Pad(port, pad);
}

void controls::AddToPanel() { panel::AddTab({"CONTROLS", DrawTab, RestoreTab}); }

void controls::Frame() {
    g_frame_x = float(g_dx.exchange(0));
    g_frame_y = float(g_dy.exchange(0));
}
