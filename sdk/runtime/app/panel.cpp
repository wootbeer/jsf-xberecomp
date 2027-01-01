// the settings panel on F10
#include "app/panel.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <imgui_internal.h>

#include "app/app.h"
#include "audio/audio.h"
#include "core/input.h"
#include "gpu/backend.h"
#include "gpu/backend_common.h"

namespace app::panel {

namespace {

std::atomic<bool> g_open{false};
std::atomic<bool> g_confirming{false};  // Defaults is asking first
Colors g_colors;
std::vector<Tab> g_tabs;
std::vector<Rows> g_game_rows;
SettingsPage g_settings_page{};  // the game's, empty without one
std::string (*g_translate)(std::string_view) = nullptr;
const char* g_hint = "";

std::string Translate(std::string_view text) { return g_translate ? g_translate(text) : std::string(text); }

// the settings page being read, and one of its rows stepped, in place of being drawn
struct Reading {
    std::vector<MenuRow> rows;
    std::string section;
    std::string stepped;
    int step = 0;
};
thread_local Reading* t_reading = nullptr;

constexpr uint32_t kMsaaValues[] = {0, 2, 4, 8};
const char* const kMsaaNames[] = {"OFF", "2x", "4x", "8x"};
constexpr uint32_t kAnisoValues[] = {0, 2, 4, 8, 16};
// a draw whose shaders are new: the last whole frame stays up a moment, the frame shows without it, or all wait
const char* const kNewShaderNames[] = {"HOLD", "SHOW", "WAIT"};
const char* const kAnisoNames[] = {"OFF", "2x", "4x", "8x", "16x"};
constexpr Renderer kRenderers[] = {Renderer::D3D12, Renderer::D3D11, Renderer::Vulkan};
const char* const kRendererNames[] = {"DIRECTX 12", "DIRECTX 11", "VULKAN"};
constexpr uint32_t kFpsCaps[] = {30, 60, 75, 90, 120, 144, 165, 240, 360, kFpsCapRefresh, 0};
// in DisplayMode order
const char* const kDisplayModeNames[] = {"FULLSCREEN", "BORDERLESS", "WINDOWED"};
const char* const kColourBlindNames[] = {"OFF", "PROTANOPIA", "DEUTERANOPIA", "TRITANOPIA"};
const char* const kDumpFormatNames[] = {"PNG", "DDS"};
constexpr uint32_t kAudioOutputs[] = {audio::kOutputAuto, audio::kOutputMono, audio::kOutputStereo,
                                      audio::kOutputSurround, audio::kOutputSurround71, audio::kOutputSpatial};
const char* const kAudioOutputNames[] = {"AUTOMATIC", "MONO", "STEREO", "SURROUND 5.1", "SURROUND 7.1", "SPATIAL"};

// render resolution in percent of the output
constexpr int kRenderMin = 20;
constexpr int kRenderMax = 200;
constexpr int kRenderStep = 5;

enum class RowId {
    Heading,
    Monitor,
    DisplayMode,
    Resolution,
    RenderResolution,
    Vsync,
    HdrOutput,
    MaxFps,
    FpsCounter,
    ColourBlind,
    Renderer,
    Msaa,
    Aniso,
    NewShaders,
    PauseOnFocusLoss,
    AudioOutput,
    InputDevices,  // its heading, then the four in order
    Player1,
    Player2,
    Player3,
    Player4,
    TextureReplacement,
    TextureDumping,
    DumpFormat,
};

struct Row {
    RowId id;
    const char* label;
};

constexpr Row kRows[] = {
    {RowId::Heading, "DISPLAY"},
    {RowId::Monitor, "MONITOR"},
    {RowId::DisplayMode, "DISPLAY MODE"},
    {RowId::Resolution, "RESOLUTION"},
    {RowId::RenderResolution, "RENDER RESOLUTION"},
    {RowId::Vsync, "VERTICAL SYNC"},
    {RowId::HdrOutput, "HDR OUTPUT"},
    {RowId::MaxFps, "MAX FRAME RATE"},
    {RowId::FpsCounter, "FPS COUNTER"},
    {RowId::ColourBlind, "COLOUR BLIND MODE"},
    {RowId::Heading, "GRAPHICS"},
    {RowId::Renderer, "RENDERER"},
    {RowId::Msaa, "MSAA"},
    {RowId::Aniso, "ANISOTROPIC FILTERING"},
    {RowId::NewShaders, "WHILE A SHADER IS BUILT"},
    {RowId::Heading, "SOUND"},
    {RowId::AudioOutput, "AUDIO MODE"},
    {RowId::Heading, "GENERAL"},
    {RowId::PauseOnFocusLoss, "PAUSE ON FOCUS LOSS"},
    {RowId::InputDevices, "INPUT DEVICES"},
    {RowId::Player1, "PLAYER 1"},
    {RowId::Player2, "PLAYER 2"},
    {RowId::Player3, "PLAYER 3"},
    {RowId::Player4, "PLAYER 4"},
    {RowId::Heading, "TEXTURES"},
    {RowId::TextureReplacement, "TEXTURE REPLACEMENT"},
    {RowId::TextureDumping, "TEXTURE DUMPING"},
    {RowId::DumpFormat, "DUMP FORMAT"},
};

// Values

template <size_t N>
int NearestIndex(const uint32_t (&values)[N], uint32_t value) {
    int best = 0;
    uint32_t best_d = UINT32_MAX;
    for (int i = 0; i < int(N); i++) {
        uint32_t d = values[i] > value ? values[i] - value : value - values[i];
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

template <size_t N>
void StepTable(const uint32_t (&values)[N], uint32_t& value, int step) {
    value = values[Wrap(NearestIndex(values, value), step, int(N))];
}

bool SameMode(const Mode& a, const Mode& b) { return a.width == b.width && a.height == b.height; }

std::string ModeText(const Mode& m) { return std::to_string(m.width) + "x" + std::to_string(m.height); }

// the settings that wait for Apply on the panel
struct DisplayChoice {
    std::string monitor;
    DisplayMode mode;
    uint32_t width;
    uint32_t height;
    Renderer renderer;
    bool operator==(const DisplayChoice&) const = default;
};

DisplayChoice CurrentDisplay() {
    const Settings& s = Get();
    return {s.monitor, s.display_mode, s.width, s.height, s.renderer};
}

// where the monitor is in the list, or the primary if it's unplugged
size_t MonitorIndex(const std::vector<Monitor>& list, const std::string& monitor) {
    size_t primary = 0;
    for (size_t i = 0; i < list.size(); i++) {
        if (list[i].device == monitor) return i;
        if (list[i].primary) primary = i;
    }
    return primary;
}

Monitor ChosenMonitor(const DisplayChoice& d) {
    std::vector<Monitor> list = Monitors();
    return list[MonitorIndex(list, d.monitor)];
}

void StepMonitor(DisplayChoice& d, int step) {
    std::vector<Monitor> list = Monitors();
    if (list.size() < 2) return;
    int index = Wrap(int(MonitorIndex(list, d.monitor)), step, int(list.size()));
    const Monitor& next = list[size_t(index)];
    d.monitor = next.primary ? "" : next.device;
    // the old resolution may not exist there
    d.width = 0;
    d.height = 0;
}

std::string MonitorText(const Monitor& m) {
    std::string text = std::to_string(m.number) + ": " + ModeText(m.desktop);
    return m.primary ? text + " (PRIMARY)" : text;
}

// smallest first so Left steps down
std::vector<Mode> ReadModes(const std::wstring& monitor) {
    std::vector<Mode> modes;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsW(monitor.c_str(), i, &dm); i++) {
        if (dm.dmBitsPerPel < 32 || dm.dmPelsWidth < 640) continue;
        Mode m{dm.dmPelsWidth, dm.dmPelsHeight};
        auto same = [&](const Mode& o) { return SameMode(o, m); };
        if (std::none_of(modes.begin(), modes.end(), same)) modes.push_back(m);
    }
    std::sort(modes.begin(), modes.end(), [](const Mode& a, const Mode& b) {
        return a.width != b.width ? a.width < b.width : a.height < b.height;
    });
    return modes;
}

const std::vector<Mode>& Modes(const std::string& monitor) {
    static std::map<std::string, std::vector<Mode>> cache;
    auto [it, fresh] = cache.try_emplace(monitor);
    if (fresh) it->second = ReadModes(std::wstring(monitor.begin(), monitor.end()));
    return it->second;
}

Mode ShownMode(const DisplayChoice& d) {
    return d.width && d.height ? Mode{d.width, d.height} : ChosenMonitor(d).desktop;
}

void StepResolution(DisplayChoice& d, int step) {
    Monitor monitor = ChosenMonitor(d);
    const std::vector<Mode>& modes = Modes(monitor.device);
    if (modes.empty()) return;
    Mode now = ShownMode(d);
    int index = 0;
    for (size_t i = 0; i < modes.size(); i++) {
        if (SameMode(modes[i], now)) index = int(i);
    }
    Mode m = modes[size_t(Wrap(index, step, int(modes.size())))];
    // the desktop's own mode is kept as 0, which follows the desktop
    bool native = SameMode(m, monitor.desktop);
    d.width = native ? 0 : m.width;
    d.height = native ? 0 : m.height;
}

int NewShaders(const Settings& s) { return !s.async_shaders ? 2 : s.hold_frames ? 0 : 1; }

// the setting an ON / OFF row flips, nullptr for any other row
bool* ToggleFlag(Settings& s, RowId id) {
    switch (id) {
        case RowId::Vsync: return &s.vsync;
        case RowId::HdrOutput: return &s.hdr_output;
        case RowId::FpsCounter: return &s.fps_counter;
        case RowId::PauseOnFocusLoss: return &s.pause_on_focus_loss;
        case RowId::TextureReplacement: return &s.custom_textures;
        case RowId::TextureDumping: return &s.dump_textures;
        default: return nullptr;
    }
}

// Direct3D 12 needs a feature level 11_0 device on the dedicated GPU, Vulkan a 1.3 one; each asked once
bool Offered(Renderer r) {
    static const bool d3d12 = gpu::D3D12Supported();
    static const bool vulkan = gpu::VulkanSupported();
    if (r == Renderer::D3D12) return d3d12;
    return r != Renderer::Vulkan || vulkan;
}

// Direct3D 11 always starts: the row has a choice when another renderer does too
bool RendererChoice() { return Offered(Renderer::D3D12) || Offered(Renderer::Vulkan); }

int RendererIndex(Renderer r) {
    auto at = std::find(std::begin(kRenderers), std::end(kRenderers), gpu::Renderer(r));
    return int(at - std::begin(kRenderers));
}

// once applied the game swaps to it at its next frame
void StepRenderer(Renderer& r, int step) {
    int i = RendererIndex(r);
    do {
        i = Wrap(i, step, int(std::size(kRenderers)));
    } while (!Offered(kRenderers[i]));
    r = kRenderers[i];
}

std::string DisplayText(RowId id, const DisplayChoice& d) {
    if (id == RowId::Monitor) return MonitorText(ChosenMonitor(d));
    if (id == RowId::DisplayMode) return kDisplayModeNames[std::min(uint32_t(d.mode), 2u)];
    if (id == RowId::Renderer) return kRendererNames[RendererIndex(d.renderer)];
    return ModeText(ShownMode(d));
}

using Port = Settings::Port;
constexpr int kPorts = Settings::kPorts;

int PlayerOf(RowId id) { return int(id) - int(RowId::Player1); }

// the player who had the controller gets this one's old one
void StepPlayer(Settings& s, int player, int step) {
    int old = s.players[player].pad;
    int pad = Wrap(old, step, kPorts);
    for (Port& p : s.players) {
        if (p.pad == pad) p.pad = old;
    }
    s.players[player].pad = pad;
}

bool Empty(const Port& p) { return !p.keyboard && p.pad < 0; }

// a port's devices without those a choice takes
Port Without(Port p, const Port& choice) {
    if (choice.keyboard) p.keyboard = false;
    if (choice.pad == p.pad) p.pad = -1;
    return p;
}

// a choice takes its devices from the other players. One that leaves player 1 none hands over the chooser's old ones,
// and is refused when there are none
bool SetPlayer(Settings& s, int player, const Port& choice) {
    Port next[kPorts];
    for (int i = 0; i < kPorts; i++) next[i] = i == player ? choice : Without(s.players[i], choice);
    if (Empty(next[0])) next[0] = Without(s.players[player], choice);
    if (Empty(next[0])) return false;
    std::copy(std::begin(next), std::end(next), s.players);
    return true;
}

// with the keyboard among the devices. An unplugged controller is left out unless the player has it now
void StepDevices(Settings& s, int player, int step) {
    Port now = s.players[player];
    std::vector<Port> list;
    int index = 0;
    for (bool keyboard : {true, false}) {
        for (int pad : {0, 1, 2, 3, -1}) {
            Port p{keyboard, pad};
            if (player == 0 && Empty(p)) continue;
            bool current = keyboard == now.keyboard && pad == now.pad;
            if (current) index = int(list.size());
            if (current || pad < 0 || input::PadConnected(pad)) list.push_back(p);
        }
    }
    for (size_t tries = 1; tries < list.size(); tries++) {
        index = Wrap(index, step, int(list.size()));
        if (SetPlayer(s, player, list[size_t(index)])) return;
    }
}

// a motor left running on a controller that changes port would be nobody's to stop
void StopMotors() {
    for (int port = 0; port < kPorts; port++) input::Rumble(port, 0, 0);
}

void Step(RowId id, int step, Settings& s) {
    if (bool* flag = ToggleFlag(s, id)) {
        *flag = !*flag;
        return;
    }
    switch (id) {
        case RowId::RenderResolution:
            s.render_percent = uint32_t(StepRange(int(s.render_percent), kRenderMin, kRenderMax, kRenderStep, step));
            break;
        case RowId::ColourBlind: s.colour_blind = uint32_t(Wrap(int(s.colour_blind), step, 4)); break;
        case RowId::MaxFps: StepTable(kFpsCaps, s.fps_cap, step); break;
        case RowId::Msaa: StepTable(kMsaaValues, s.msaa, step); break;
        case RowId::Aniso: StepTable(kAnisoValues, s.aniso, step); break;
        case RowId::NewShaders: {
            int next = Wrap(NewShaders(s), step, int(std::size(kNewShaderNames)));
            s.async_shaders = next != 2;
            s.hold_frames = next != 1;
            break;
        }
        case RowId::AudioOutput:
            StepTable(kAudioOutputs, s.audio_output, step);
            audio::SetOutputMode(s.audio_output);
            break;
        case RowId::Player1:
        case RowId::Player2:
        case RowId::Player3:
        case RowId::Player4:
            StopMotors();
            if (kGame.keyboard) StepDevices(s, PlayerOf(id), step);
            else StepPlayer(s, PlayerOf(id), step);
            break;
        case RowId::DumpFormat: s.texture_dump_format = uint32_t(Wrap(int(s.texture_dump_format), step, 2)); break;
        default: break;
    }
}

std::string FpsCapText(uint32_t cap) {
    if (cap == kFpsCapRefresh) return "REFRESH RATE";
    return cap ? std::to_string(cap) : "UNLIMITED";
}

std::string RenderText(const Settings& s) {
    Mode out = ShownMode(CurrentDisplay());
    Mode render{out.width * s.render_percent / 100, out.height * s.render_percent / 100};
    return std::to_string(s.render_percent) + "% (" + ModeText(render) + ")";
}

std::string PlayerText(const Port& p) {
    bool keyboard = kGame.keyboard && p.keyboard;
    if (p.pad < 0) return keyboard ? "KEYBOARD" : "NOT CONNECTED";
    std::string name = "CONTROLLER " + std::to_string(p.pad + 1);
    if (keyboard) return "KEYBOARD + " + name;
    return input::PadConnected(p.pad) ? name : name + " (UNPLUGGED)";
}

std::string Text(RowId id, Settings& s) {
    if (id == RowId::HdrOutput && !gpu::HdrOn()) return "NOT SUPPORTED";
    if (bool* flag = ToggleFlag(s, id)) return *flag ? "ON" : "OFF";
    switch (id) {
        case RowId::RenderResolution: return RenderText(s);
        case RowId::ColourBlind: return kColourBlindNames[std::min(s.colour_blind, 3u)];
        case RowId::MaxFps: return FpsCapText(kFpsCaps[NearestIndex(kFpsCaps, s.fps_cap)]);
        case RowId::Msaa: return kMsaaNames[NearestIndex(kMsaaValues, s.msaa)];
        case RowId::Aniso: return kAnisoNames[NearestIndex(kAnisoValues, s.aniso)];
        case RowId::NewShaders: return kNewShaderNames[NewShaders(s)];
        case RowId::AudioOutput: return kAudioOutputNames[NearestIndex(kAudioOutputs, s.audio_output)];
        case RowId::Player1:
        case RowId::Player2:
        case RowId::Player3:
        case RowId::Player4: return PlayerText(s.players[PlayerOf(id)]);
        case RowId::DumpFormat: return kDumpFormatNames[std::min(s.texture_dump_format, 1u)];
        default: return "";
    }
}

// Changes

// closing the panel drops them
std::atomic<bool> g_display_held{false};
DisplayChoice g_held;

bool WaitsForApply(RowId id) {
    bool display = id == RowId::Monitor || id == RowId::DisplayMode || id == RowId::Resolution;
    return display || id == RowId::Renderer;
}

void HoldDisplay(RowId id, int step) {
    if (!g_display_held) g_held = CurrentDisplay();
    if (id == RowId::Monitor) StepMonitor(g_held, step);
    else if (id == RowId::DisplayMode) g_held.mode = DisplayMode(Wrap(int(g_held.mode), step, 3));
    else if (id == RowId::Renderer) StepRenderer(g_held.renderer, step);
    else StepResolution(g_held, step);
    g_display_held = !(g_held == CurrentDisplay());
}

void ApplyHeld() {
    Settings& s = Get();
    s.renderer = g_held.renderer;
    bool display = !(g_held == CurrentDisplay());
    s.monitor = g_held.monitor;
    s.display_mode = g_held.mode;
    s.width = g_held.width;
    s.height = g_held.height;
    g_display_held = false;
    if (display) ApplyDisplay();
    Save();
}

bool Held() { return g_settings_page.held ? g_settings_page.held() : g_display_held.load(); }

void Apply() {
    if (g_settings_page.apply) g_settings_page.apply();
    else ApplyHeld();
}

void ChangeRow(RowId id, int step) {
    if (WaitsForApply(id)) {
        HoldDisplay(id, step);
        return;
    }
    Step(id, step, Get());
    Save();
}

void RestoreDefaults() {
    std::string join_ip = Get().join_ip;  // no row on the panel
    StopMotors();
    Get() = Settings{};
    Get().join_ip = join_ip;
    audio::SetOutputMode(Get().audio_output);
    g_display_held = false;
    for (const Rows& rows : g_game_rows) {
        if (rows.restore) rows.restore();
    }
    ApplyDisplay();
    Save();
}

// shown dimmed and left as it is
bool Greyed(RowId id) {
    if (id == RowId::Renderer) return !RendererChoice();
    if (id == RowId::HdrOutput) return !gpu::HdrOn();
    return id == RowId::DumpFormat && !Get().dump_textures;
}

// left out where the game keeps its own frame rate, or has an FPS counter or player ports of its own
bool Hidden(RowId id) {
    if (id == RowId::MaxFps) return kGame.title_frame_rate;
    if (id >= RowId::InputDevices && id <= RowId::Player4) return GameKeepsPlayers();
    return id == RowId::FpsCounter && kGame.own_counter;
}

// The controller. SDL's pads, as ImGui's own support only knows the first XInput one

// XINPUT_GAMEPAD button masks
enum Button : uint16_t {
    kDpadUp = 0x0001,
    kDpadDown = 0x0002,
    kDpadLeft = 0x0004,
    kDpadRight = 0x0008,
    kStart = 0x0010,
    kBack = 0x0020,
    kLeftShoulder = 0x0100,
    kRightShoulder = 0x0200,
    kA = 0x1000,
    kB = 0x2000,
    kX = 0x4000,
};
constexpr uint16_t kOpenButtons = kBack | kStart;  // held together, F10
uint16_t g_held_buttons = 0;
uint16_t g_sent_buttons = 0;     // to ImGui as keys
uint16_t g_pressed_buttons = 0;  // went down this frame
bool g_on_option = false;        // the focused row is an option
std::atomic<bool> g_controller{false};  // used last, not the keyboard or mouse
std::atomic<bool> g_show_focus{false};  // the controller or arrow keys pick the row, not the mouse
bool g_hidden_focus = false;            // a row in view has the focus and nothing shows it
bool g_first_arrow = false;             // this frame's key only showed the focus
std::atomic<bool> g_left_alone{false};  // LeaveController

bool Pressed(Button button) { return g_pressed_buttons & button; }

bool OpenHeld(uint16_t buttons) { return (buttons & kOpenButtons) == kOpenButtons; }

// F10, Escape or the buttons; a question is taken back first
void Switch() {
    if (g_confirming) g_confirming = false;
    else Toggle();
}

// the dpad and A as the keys ImGui moves and presses with
void SendKeys(uint16_t buttons) {
    constexpr std::pair<Button, ImGuiKey> kKeys[] = {
        {kDpadUp, ImGuiKey_UpArrow},
        {kDpadDown, ImGuiKey_DownArrow},
        {kDpadLeft, ImGuiKey_LeftArrow},
        {kDpadRight, ImGuiKey_RightArrow},
        {kA, ImGuiKey_Space},
    };
    // changes only, or an idle controller would let go of the keyboard's keys
    for (auto [button, key] : kKeys) {
        if ((buttons ^ g_sent_buttons) & button) ImGui::GetIO().AddKeyEvent(key, buttons & button);
    }
    g_sent_buttons = buttons;
}

void ReadController() {
    bool front = GetForegroundWindow() == static_cast<HWND>(Window());
    uint16_t held = front ? input::HeldOnAnyController() : 0;
    uint16_t pressed = held & ~g_held_buttons;
    g_held_buttons = held;
    if (pressed) g_controller = g_show_focus = true;
    if (OpenHeld(held) && (pressed & kOpenButtons) && !g_left_alone) Switch();
    bool used = IsOpen() && !g_left_alone;
    g_pressed_buttons = used ? pressed : 0;
    // a button held since before the panel opened does nothing on it
    SendKeys(used ? held & (g_sent_buttons | pressed) : 0);
}

// what the game gets from a port. Back and Start come late, so the first one down waits to see if the other follows
constexpr std::chrono::milliseconds kOpenWait{100};

struct Change {
    std::chrono::steady_clock::time_point at;
    uint16_t buttons;
};
struct GamePort {
    std::mutex lock;
    uint32_t kept = 0;  // buttons the game does not get until each is let go: Pad::buttons' bits, then Pad::analog's
    uint16_t now = 0;
    uint16_t shown = 0;
    std::deque<Change> waiting;
};
GamePort g_ports[kPorts];

// what is held and kept is let go of in the pad
void LeaveOutKept(GamePort& p, input::Pad& pad) {
    if (!p.kept) return;
    constexpr int kPressed = 30;  // a trigger may rest a little off zero
    uint32_t down = pad.buttons;
    for (int i = 0; i < 8; i++) down |= uint32_t(pad.analog[i] > kPressed) << (16 + i);
    p.kept &= down;
    pad.buttons &= uint16_t(~p.kept);
    for (int i = 0; i < 8; i++)
        if (p.kept >> (16 + i) & 1) pad.analog[i] = 0;
}

uint16_t Late(GamePort& p, uint16_t buttons) {
    auto time = std::chrono::steady_clock::now();
    if (buttons != p.now) p.waiting.push_back({time, buttons});
    p.now = buttons;
    // one a poll, so the game never misses a short tap
    if (!p.waiting.empty() && time - p.waiting.front().at >= kOpenWait) {
        p.shown = p.waiting.front().buttons;
        p.waiting.pop_front();
    }
    return p.shown;
}

// window thread
void NoteMouseKeyboard(uint32_t msg, intptr_t lp) {
    constexpr int kNudge = 4;  // pixels; a controller rumbling on the desk moves the mouse
    static int rest_x = 0;
    static int rest_y = 0;
    switch (msg) {
        case WM_MOUSEMOVE: {
            int x = int16_t(lp);
            int y = int16_t(lp >> 16);
            if (g_show_focus && std::abs(x - rest_x) + std::abs(y - rest_y) <= kNudge) return;
            g_controller = g_show_focus = false;
            rest_x = x;
            rest_y = y;
            break;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: g_controller = false; break;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_MOUSEWHEEL: g_controller = g_show_focus = false; break;
    }
}

// the panel's cursor goes, and nothing lights up under it, while the controller is used
void UpdateCursor() {
    static bool was_open = false;
    static bool was_hidden = false;
    bool open = IsOpen();
    bool hide = open && g_controller;
    ImGuiIO& io = ImGui::GetIO();
    // the cursor is ImGui's only over the panel
    if (open) io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    else io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    if (hide) {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
        ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    } else {
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    }
    // Windows only asks for the cursor once the mouse moves
    HWND hwnd = static_cast<HWND>(Window());
    if (open != was_open || hide != was_hidden) {
        PostMessageW(hwnd, WM_SETCURSOR, WPARAM(hwnd), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    }
    was_open = open;
    was_hidden = hide;
}

// an arrow key with no row lit only shows the one it starts from
void UpdateFocus() {
    bool arrow = false;
    for (ImGuiKey key : {ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow, ImGuiKey_RightArrow}) {
        arrow |= ImGui::IsKeyPressed(key);
    }
    g_first_arrow = arrow && !g_show_focus && g_hidden_focus;
    if (g_first_arrow) ImGui::NavMoveRequestCancel();
    if (arrow) g_show_focus = true;
    ImGui::GetCurrentContext()->NavDisableHighlight = !g_show_focus;
}

// Drawing

constexpr float kValueEms = 13.0f;  // the value column's width

// the last item has the selected colour, focused or under the mouse
bool Lit() { return ItemFocused() || ImGui::IsItemHovered(); }

// the last item's background when it is the focused row
bool FillFocused() {
    if (!ItemFocused()) return false;
    ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                              ImGui::GetColorU32(ImGuiCol_Header));
    return true;
}

// the focused row's arrow keys, as a step
int FocusedStep() {
    if (g_first_arrow) return 0;
    return int(ImGui::IsKeyPressed(ImGuiKey_RightArrow)) - int(ImGui::IsKeyPressed(ImGuiKey_LeftArrow));
}

// only the arrow, its box lit under the mouse and while the focused row's key or dpad is held
bool Arrow(const char* id, ImGuiDir dir, bool lit) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, lit ? ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered) : ImVec4(0, 0, 0, 0));
    bool clicked = ImGui::ArrowButton(id, dir);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    return clicked;
}

// the value centred between its arrows; a click on one is a step
int ValueBlock(const RowBox& box, const char* value, const ImVec4& text, bool focused) {
    const ImGuiStyle& style = ImGui::GetStyle();
    int step = 0;
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav | ImGuiItemFlags_ButtonRepeat, true);  // held arrows keep stepping
    float block_x = box.row_x + box.row_w - box.block_w;
    ImGui::SetCursorPos(ImVec2(block_x, box.row_y));
    if (Arrow("##dec", ImGuiDir_Left, focused && ImGui::IsKeyDown(ImGuiKey_LeftArrow))) step = -1;
    float value_x = block_x + box.row_h + style.ItemSpacing.x;
    float pad = (box.value_w - ImGui::CalcTextSize(value).x) * 0.5f;
    ImGui::SetCursorPos(ImVec2(value_x + std::max(pad, 0.0f), box.row_y));
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(text, "%s", value);
    ImGui::SetCursorPos(ImVec2(value_x + box.value_w + style.ItemSpacing.x, box.row_y));
    if (Arrow("##inc", ImGuiDir_Right, focused && ImGui::IsKeyDown(ImGuiKey_RightArrow))) step = 1;
    ImGui::PopItemFlag();
    return step;
}

void DrawRow(const Row& r, const char* shown = nullptr) {
    if (r.id == RowId::Heading || r.id == RowId::InputDevices) {
        Section(r.label);
        return;
    }
    std::string value = Text(r.id, Get());
    if (WaitsForApply(r.id)) value = DisplayText(r.id, g_display_held ? g_held : CurrentDisplay());
    bool greyed = Greyed(r.id);
    bool dimmed = greyed && !t_reading;
    // no BeginDisabled: ImGui would jump over the row, the last one included
    if (dimmed) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().DisabledAlpha);
    int step = OptionRow(shown ? shown : r.label, value.c_str());
    if (dimmed) ImGui::PopStyleVar();
    if (step && !greyed) ChangeRow(r.id, step);
}

void DrawRows() {
    for (const Row& r : kRows) {
        if (!Hidden(r.id)) DrawRow(r);
        for (const Rows& rows : g_game_rows) {
            if (std::string_view(rows.after) == r.label) rows.draw();
        }
    }
}

std::vector<MenuRow> ReadRows(const std::string& stepped, int step) {
    Reading reading{.rows = {}, .section = {}, .stepped = stepped, .step = step};
    t_reading = &reading;
    DrawRows();
    t_reading = nullptr;
    return reading.rows;
}

// the list of resolutions went around its end
bool WentAround(int step) {
    Mode from = ShownMode(CurrentDisplay());
    Mode to = ShownMode(g_held);
    bool up = to.width != from.width ? to.width > from.width : to.height > from.height;
    return up != (step > 0);
}

// Pages, the settings first and then the game's tabs

int g_page = 0;
std::atomic<const char*> g_asked{nullptr};  // by ShowTab
std::atomic<bool> g_focus_first{true};      // the page's first row takes the focus

int PageCount() { return int(g_tabs.size()) + 1; }

const char* PageTitle(int page) {
    if (page) return g_tabs[size_t(page - 1)].title;
    return g_settings_page.title ? g_settings_page.title : "SETTINGS";
}

const Tab* GameTab() { return g_page ? &g_tabs[size_t(g_page - 1)] : nullptr; }

// one tab a page, as wide as they share the line; LB / RB step them
void DrawTabs() {
    int count = PageCount();
    int step = int(Pressed(kRightShoulder)) - int(Pressed(kLeftShoulder));
    if (count < 2 || g_confirming) step = 0;
    if (step) {
        g_page = Wrap(g_page, step, count);
        g_focus_first = true;
    }
    if (const char* asked = g_asked.exchange(nullptr)) {
        for (int i = 1; i < count; i++) {
            if (std::string_view(g_tabs[size_t(i - 1)].title) == asked) {
                g_page = i;
                step = 1;
            }
        }
    }
    ImGui::PushStyleColor(ImGuiCol_Tab, g_colors.tab);
    ImGui::PushStyleColor(ImGuiCol_TabHovered, g_colors.tab_hovered);
    ImGui::PushStyleColor(ImGuiCol_TabSelected, g_colors.selected);
    ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, g_colors.border);
    ImGui::PushStyleVar(ImGuiStyleVar_TabRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_TabBarBorderSize, 0.0f);  // the line under the tabs sticks out past them
    if (ImGui::BeginTabBar("##pages")) {
        float gaps = ImGui::GetStyle().ItemInnerSpacing.x * float(count - 1);
        float w = (ImGui::GetContentRegionAvail().x - gaps) / float(count);
        for (int i = 0; i < count; i++) {
            ImGui::SetNextItemWidth(w);
            const ImVec4& open = g_colors.selected_text.w > 0 ? g_colors.selected_text : g_colors.heading;
            ImGui::PushStyleColor(ImGuiCol_Text, i == g_page ? open : g_colors.text);
            ImGuiTabItemFlags select = step && i == g_page ? ImGuiTabItemFlags_SetSelected : 0;
            std::string title = Translate(PageTitle(i)) + "###" + PageTitle(i);
            if (ImGui::BeginTabItem(title.c_str(), nullptr, select)) {
                if (!step) g_page = i;
                ImGui::EndTabItem();
            }
            ImGui::PopStyleColor();
        }
        ImGui::EndTabBar();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(4);
}

void RestorePage() {
    if (const Tab* tab = GameTab()) tab->restore();
    else if (g_settings_page.restore) g_settings_page.restore();
    else RestoreDefaults();
}

std::string RestoreQuestion() {
    std::string text = Translate("Reset * to default?");
    return text.replace(text.find('*'), 1, Translate(PageTitle(g_page)));
}

void DrawConfirm() {
    constexpr const char* kPopup = "##confirm";
    if (g_confirming && !ImGui::IsPopupOpen(kPopup)) ImGui::OpenPopup(kPopup);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize;
    if (!ImGui::BeginPopupModal(kPopup, nullptr, kFlags)) return;
    float em = ImGui::GetFontSize();
    ImGui::TextUnformatted(RestoreQuestion().c_str());
    ImGui::Dummy(ImVec2(0, em * 0.5f));
    ImVec2 size(em * 10, 0);
    bool reset = ImGui::Button(Translate("Reset").c_str(), size);
    ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    bool cancel = ImGui::Button(Translate("Cancel").c_str(), size) || Pressed(kB);
    if (reset) RestorePage();
    if (reset || cancel) g_confirming = false;
    if (!g_confirming) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// with the button that does the same while the controller is used
bool FooterButton(const char* label, const char* button, float width) {
    std::string text = Translate(label);
    if (g_controller) text += std::string(" (") + button + ")";
    return ImGui::Button((text + "###" + label).c_str(), ImVec2(width, 0));
}

// B, X and A press them too. On anything but an option A is that item's own press
void DrawButtons() {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(Translate(g_hint).c_str());
    ImGui::SameLine();
    const Tab* tab = GameTab();
    bool settings = !tab || tab->restore;
    int count = settings ? 3 : 1;
    float bw = ImGui::GetFontSize() * 8;
    float gaps = ImGui::GetStyle().ItemSpacing.x * float(count - 1);
    float pad = ImGui::GetContentRegionAvail().x - bw * float(count) - gaps;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(pad, 0.0f));
    bool asking = g_confirming;
    bool back = FooterButton("Back", "B", bw);
    if (back || (Pressed(kB) && !asking)) Toggle();
    if (!settings) return;
    ImGui::SameLine();
    bool defaults = FooterButton("Defaults", "X", bw);
    if (defaults || Pressed(kX)) g_confirming = true;
    ImGui::SameLine();
    ImGui::BeginDisabled(!Held());
    bool apply = FooterButton("Apply", "A", bw);
    ImGui::EndDisabled();
    if (Pressed(kA) && g_on_option && !asking) apply = true;
    if (apply && Held()) Apply();
}

int PushColors() {
    const Colors& c = g_colors;
    const std::pair<ImGuiCol, ImVec4> colors[] = {
        {ImGuiCol_WindowBg, c.background}, {ImGuiCol_PopupBg, c.background}, {ImGuiCol_Border, c.border},
        {ImGuiCol_Text, c.text},
        {ImGuiCol_Header, c.selected}, {ImGuiCol_HeaderHovered, c.selected}, {ImGuiCol_HeaderActive, c.selected},
        {ImGuiCol_Button, c.button}, {ImGuiCol_ButtonHovered, c.button_hovered},
        {ImGuiCol_ButtonActive, c.button_hovered}, {ImGuiCol_FrameBg, c.tab}, {ImGuiCol_FrameBgHovered, c.tab_hovered},
        {ImGuiCol_FrameBgActive, c.selected}, {ImGuiCol_ScrollbarGrab, c.selected},
        {ImGuiCol_ScrollbarGrabHovered, c.button_hovered}, {ImGuiCol_ScrollbarGrabActive, c.border},
        {ImGuiCol_Separator, c.line}, {ImGuiCol_NavHighlight, c.border}, {ImGuiCol_TextSelectedBg, c.button_hovered},
    };
    for (const auto& [slot, color] : colors) ImGui::PushStyleColor(slot, color);
    return int(std::size(colors));
}

// top left, 12 high and 8 in on a frame 480 high, as the other recomps draw theirs
void DrawFpsCounter(double fps) {
    constexpr float kSize = 12;
    constexpr float kMargin = 8;
    float unit = ImGui::GetIO().DisplaySize.y / 480;
    char text[32];
    std::snprintf(text, sizeof(text), "FPS: %.1f", fps);
    auto draw = [&](float at, ImU32 colour) {
        ImVec2 pos(at * unit, at * unit);
        ImGui::GetForegroundDrawList()->AddText(ImGui::GetFont(), kSize * unit, pos, colour, text);
    };
    draw(kMargin + 1, IM_COL32_BLACK);
    draw(kMargin, IM_COL32_WHITE);
}

void DrawTitle(const char* title) {
    float pad = (ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(title).x) * 0.5f;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(pad, 0.0f));
    ImGui::TextUnformatted(title);
}

// at the ends of the title's line, over the tabs they step
void DrawShoulders() {
    if (PageCount() < 2 || !g_controller) return;
    float left = ImGui::GetCursorPosX();
    float right = left + ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("RB").x;
    float y = ImGui::GetCursorPosY();
    ImGui::TextUnformatted("LB");
    ImGui::SetCursorPos(ImVec2(right, y));
    ImGui::TextUnformatted("RB");
    ImGui::SetCursorPos(ImVec2(left, y));
}

// the first row brings the heading above it into view
void ShowTopHeading() {
    const ImGuiWindow* rows = ImGui::GetCurrentWindow();
    bool moved = ImGui::GetCurrentContext()->NavJustMovedToId && ImGui::IsWindowFocused();
    if (moved && rows->NavRectRel[ImGuiNavLayer_Main].Min.y < ImGui::GetFontSize() * 3) ImGui::SetScrollY(0);
}

constexpr float kPanelWide = 50.0f;  // in letters' heights, as the next
constexpr float kPanelHigh = 32.0f;

void DrawPanel() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(em * kPanelWide, em * kPanelHigh), ImGuiCond_Always);
    int colors = PushColors();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 1.6f, em * 1.2f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, std::max(1.0f, std::round(em / 16)));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(std::round(em * 0.3f), std::round(em * 0.23f)));
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar;
    if (ImGui::Begin("##settings", nullptr, kFlags)) {
        // a controller has its own buttons for the tabs and the footer
        bool rows_only = g_controller;
        DrawShoulders();
        DrawTitle(Translate("SETTINGS").c_str());
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, rows_only);
        DrawTabs();
        ImGui::PopItemFlag();
        float footer = ImGui::GetFrameHeightWithSpacing() + em;
        ImGui::BeginChild("##rows", ImVec2(0, -footer), ImGuiChildFlags_NavFlattened);
        g_hint = "";
        g_on_option = false;
        g_hidden_focus = false;
        bool off_rows = rows_only && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup) &&
                        !ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
        if (g_focus_first || off_rows) ImGui::SetKeyboardFocusHere();
        g_focus_first = false;
        if (const Tab* tab = GameTab()) tab->draw();
        else if (g_settings_page.draw) g_settings_page.draw();
        else DrawRows();
        // past the last row is the first; the keyboard reaches the tabs and the footer there instead
        ImGui::NavMoveRequestTryWrapping(ImGui::GetCurrentWindow(), ImGuiNavMoveFlags_LoopY);
        ShowTopHeading();
        ImGui::EndChild();
        ImGui::Separator();
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, rows_only);
        DrawButtons();
        ImGui::PopItemFlag();
        DrawConfirm();
    }
    ImGui::End();
    ImGui::PopStyleVar(6);
    ImGui::PopStyleColor(colors);
}

}  // namespace

void SetColors(const Colors& colors) { g_colors = colors; }

const Colors& GetColors() { return g_colors; }

void AddTab(const Tab& tab) { g_tabs.push_back(tab); }

void AddRows(const Rows& rows) { g_game_rows.push_back(rows); }

void SetSettingsPage(const SettingsPage& page) { g_settings_page = page; }

void SettingRow(const char* label, const char* shown) {
    for (const Row& r : kRows) {
        if (r.id != RowId::Heading && std::string_view(r.label) == label) return DrawRow(r, shown);
    }
}

void RestoreVideo() {
    Settings s;
    const Settings& now = Get();
    s.join_ip = now.join_ip;
    s.audio_output = now.audio_output;
    s.pause_on_focus_loss = now.pause_on_focus_loss;
    std::copy(std::begin(now.players), std::end(now.players), std::begin(s.players));
    Get() = s;
    g_display_held = false;
    ApplyDisplay();
    Save();
}

void SetTranslation(std::string (*translate)(std::string_view english)) { g_translate = translate; }

std::vector<MenuRow> SettingsRows() { return ReadRows("", 0); }

void StepSettingsRow(const std::string& label, int step) {
    g_display_held = false;
    ReadRows(label, step);
    if (!g_display_held) return;
    // applied at once, the largest resolution would jump to the smallest
    if (label == "RESOLUTION" && WentAround(step)) g_display_held = false;
    else ApplyHeld();
}

void SetHint(const char* text) { g_hint = text; }

int Wrap(int index, int step, int count) {
    index = (index + step) % count;
    return index < 0 ? index + count : index;
}

int StepRange(int value, int lo, int hi, int inc, int step) {
    int count = (hi - lo) / inc + 1;
    return lo + inc * Wrap((std::clamp(value, lo, hi) - lo) / inc, step, count);
}

RowBox MeasureRow() {
    const ImGuiStyle& style = ImGui::GetStyle();
    RowBox box;
    box.row_w = ImGui::GetContentRegionAvail().x;
    box.row_h = ImGui::GetFrameHeight();
    box.value_w = ImGui::GetFontSize() * kValueEms;
    box.block_w = box.row_h * 2 + box.value_w + style.ItemSpacing.x * 2;
    box.row_x = ImGui::GetCursorPosX();
    box.row_y = ImGui::GetCursorPosY();
    return box;
}

void RowLabel(const RowBox& box, const char* label) {
    ImGui::SetCursorPos(ImVec2(box.row_x + ImGui::GetStyle().ItemInnerSpacing.x, box.row_y));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(Translate(label).c_str());
}

void EndRow(const RowBox& box) {
    ImGui::SetCursorPos(ImVec2(box.row_x, box.row_y));
    ImGui::Dummy(ImVec2(box.row_w, box.row_h));
}

bool ItemFocused() {
    // the arrow keys start from the row under the mouse, its own arrows included
    bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem);
    if (hovered && !g_show_focus) ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
    if (!ImGui::IsItemFocused()) return false;
    g_hidden_focus = ImGui::IsItemVisible() && !hovered;
    return g_show_focus;
}

const ImVec4& TextOn(bool selected) {
    return selected && g_colors.selected_text.w > 0 ? g_colors.selected_text : g_colors.text;
}

void Section(const char* title) {
    if (t_reading) {
        t_reading->section = title;
        return;
    }
    float em = ImGui::GetFontSize();
    ImGui::Dummy(ImVec2(0, std::round(em * 0.5f)));
    ImGui::PushStyleColor(ImGuiCol_Text, g_colors.heading);
    ImGui::TextUnformatted(Translate(title).c_str());
    ImGui::PopStyleColor();
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, std::round(em * 0.2f)));
}

int OptionRow(const char* label, const char* value) {
    if (t_reading) {
        t_reading->rows.push_back({t_reading->section, label, value});
        return t_reading->stepped == label ? t_reading->step : 0;
    }
    RowBox box = MeasureRow();
    ImGui::PushID(label);
    int step = 0;
    ImGui::Selectable("##row", false, ImGuiSelectableFlags_AllowOverlap, ImVec2(box.row_w, box.row_h));
    const ImVec4& text = TextOn(Lit());
    bool focused = FillFocused();
    if (focused) {
        step = FocusedStep();
        g_on_option = true;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, text);
    RowLabel(box, label);
    ImGui::PopStyleColor();
    if (int clicked = ValueBlock(box, Translate(value).c_str(), text, focused)) step = clicked;
    ImGui::PopID();
    EndRow(box);
    return step;
}

// where the last button of this frame ended, to see whether it is what comes right above
struct ButtonEnd {
    ImGuiID window = 0;
    int frame = -1;
    float y = 0;
};
static ButtonEnd g_button_end;

static bool BelowButton() {
    const ButtonEnd& b = g_button_end;
    return b.window == ImGui::GetCurrentWindow()->ID && b.frame == ImGui::GetFrameCount() && b.y == ImGui::GetCursorPosY();
}

void Gap() { ImGui::SetCursorPosY(ImGui::GetCursorPosY() + std::round(ImGui::GetFontSize() * 0.5f)); }

void Note(const char* text) {
    if (t_reading) return;
    if (BelowButton()) Gap();
    ImGui::TextUnformatted(text);
}

bool ButtonRow(const char* label, const char* shown, bool can) {
    if (t_reading) return false;
    // rows and headings have room of their own, text and other buttons do not
    float above = ImGui::GetCurrentWindow()->DC.PrevLineSize.y;
    bool text_above = above > ImGui::GetFontSize() * 0.9f && above != ImGui::GetFrameHeight();
    if (BelowButton() || text_above) Gap();
    constexpr float kLeastEms = 8.0f;  // the footer's
    RowBox box = MeasureRow();
    float em = ImGui::GetFontSize();
    std::string text = Translate(shown ? shown : label);
    ImVec2 letters = ImGui::CalcTextSize(text.c_str());
    float indent = can ? std::round(box.row_h * 0.5f + em * 0.3f) : 0.0f;
    ImVec2 size(std::min(std::max(letters.x + em * 1.5f, em * kLeastEms), box.row_w - indent), box.row_h);
    float x = box.row_x + indent;
    ImGui::SetCursorPosX(x);
    ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::PushID(label);
    if (!can) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * ImGui::GetStyle().DisabledAlpha);
    for (ImGuiCol slot : {ImGuiCol_Header, ImGuiCol_HeaderHovered, ImGuiCol_HeaderActive}) {
        ImGui::PushStyleColor(slot, ImVec4(0, 0, 0, 0));  // the box below is its background
    }
    bool picked = ImGui::Selectable("##row", false, ImGuiSelectableFlags_None, size);
    ImGui::PopStyleColor(3);
    bool lit = Lit();
    if (can) {
        ImVec2 end(at.x + size.x, at.y + size.y);
        ImDrawList* list = ImGui::GetWindowDrawList();
        list->AddRectFilled(at, end, ImGui::GetColorU32(lit ? ImGuiCol_ButtonHovered : ImGuiCol_Button));
        list->AddRect(at, end, ImGui::GetColorU32(ImGuiCol_Border), 0, 0, ImGui::GetStyle().FrameBorderSize);
    } else if (lit) {
        FillFocused();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, lit && can ? g_colors.heading : TextOn(lit));
    float pad = can ? std::round((size.x - letters.x) * 0.5f) : ImGui::GetStyle().ItemInnerSpacing.x;
    ImGui::SetCursorPos(ImVec2(x + std::max(pad, 0.0f), box.row_y));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopStyleColor();
    if (!can) ImGui::PopStyleVar();
    ImGui::PopID();
    EndRow(box);
    if (can) g_button_end = {ImGui::GetCurrentWindow()->ID, ImGui::GetFrameCount(), ImGui::GetCursorPosY()};
    return picked && can;
}

bool IsOpen() { return g_open.load(std::memory_order_relaxed); }

void KeepHeld() {
    for (GamePort& p : g_ports) {
        std::lock_guard lock(p.lock);
        p.kept = ~0u;  // the next read leaves those that are down
    }
}

void Toggle() {
    if (IsOpen()) {
        KeepHeld();
    } else {
        g_focus_first = true;
        g_show_focus = g_controller.load();
    }
    g_open.store(!IsOpen(), std::memory_order_relaxed);
    g_display_held = false;
    if (g_settings_page.drop) g_settings_page.drop();
}

void ShowTab(const char* title) {
    g_asked = title;
    if (!IsOpen()) Toggle();
}

void LeaveController(bool leave) { g_left_alone = leave; }

void Draw(double fps) {
    ImGuiIO& io = ImGui::GetIO();
    ReadController();
    io.KeyRepeatRate = 0.1f;  // held arrows step ten times a second, ImGui's twenty is too fast for settings
    // whole pixels, or the rows' rounding makes the list longer as it scrolls and its end is never reached. The panel is
    // about 640 pixels across at ImGui's own size: a narrow window has it smaller
    float narrow = std::max(std::floor(PanelTextPixels(0) * io.DisplaySize.x / 640.0f), 6.0f);
    io.FontGlobalScale = std::min(PanelTextPixels(io.DisplaySize.y), narrow) / ImGui::GetFont()->FontSize;
    io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;  // ReadController does it
    ImGui::GetStyle().Colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.5f);
    UpdateCursor();
    if (IsOpen()) UpdateFocus();
    if (Get().fps_counter && !Hidden(RowId::FpsCounter)) DrawFpsCounter(fps);
    if (!IsOpen()) return;
    // its letters are larger than what else is drawn over the game, and whole pixels too; it fits in the window
    constexpr float kLarger = 1.2f;
    constexpr float kRoom = 0.98f;
    float fits = std::floor(std::min(io.DisplaySize.x / kPanelWide, io.DisplaySize.y / kPanelHigh) * kRoom);
    float want = PanelTextPixels(io.DisplaySize.y) * kLarger;
    if (!kGame.font && !kGame.picture_font) {
        // ImGui's own font is made of pixels: as large as a game's would be, and sharp only at whole multiples
        float own = ImGui::GetFont()->FontSize;
        want *= 16.0f / own;
        float times = std::min(std::round(want / own), std::floor(fits / own));
        if (times >= 2) want = own * times;
    }
    float pixels = std::max(std::min(std::round(want), fits), 6.0f);
    float others = io.FontGlobalScale;
    io.FontGlobalScale = pixels / ImGui::GetFont()->FontSize;
    ImGui::SetCurrentFont(ImGui::GetFont());  // it reads the scale
    DrawPanel();
    io.FontGlobalScale = others;
    ImGui::SetCurrentFont(ImGui::GetFont());
}

// F10 is a system key, so Windows' menu key handling is kept away from it
bool Message(void*, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result) {
    NoteMouseKeyboard(msg, lp);
    if (msg == WM_SYSKEYUP && wp == VK_F10) {
        *result = 0;
        return true;
    }
    bool pressed = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !(lp & (1 << 30));  // bit 30: a held key's repeat
    if (!pressed || (wp != VK_F10 && !(wp == VK_ESCAPE && IsOpen()))) return false;
    Switch();
    *result = 0;
    return true;
}

void Pad(int port, input::Pad& pad) {
    if (port < 0 || port >= kPorts) return;
    GamePort& p = g_ports[port];
    std::lock_guard lock(p.lock);
    // the controller's own: a key the game puts on Start doesn't wait
    uint16_t open = pad.buttons & input::PolledButtons() & kOpenButtons;
    // the buttons that opened or closed the panel stay from the game until they are let go
    if (IsOpen() || OpenHeld(open)) {
        p.kept = ~0u;
        p.waiting.clear();
        p.now = 0;
        p.shown = 0;
        pad = input::Pad{.connected = pad.connected};
        return;
    }
    LeaveOutKept(p, pad);
    open &= pad.buttons;
    pad.buttons = uint16_t((pad.buttons & ~open) | Late(p, open));
}

}  // namespace app::panel
