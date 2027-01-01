#include "common/options.h"

#include <algorithm>
#include <iterator>
#include <string>

#include <imgui.h>

#include "app/app.h"
#include "app/panel.h"
#include "audio/audio.h"
#include "common/controls.h"
#include "common/saves.h"
#include "common/shell.h"
#include "common/steam.h"
#include "common/widescreen.h"
#include "core/input.h"
#include "core/log.h"

namespace {

using namespace app;

constexpr const char* kSmoothing[] = {"OFF", "FXAA", "SMAA LOW", "SMAA MEDIUM", "SMAA HIGH", "SMAA ULTRA"};
constexpr uint32_t kSmoothingValues[] = {0, Options::kFxaa, 1, 2, 3, 4};
constexpr const char* kLevels[] = {"OFF", "LOW", "HIGH"};
constexpr const char* kSubBass[] = {"OFF", "EFFECTS", "EFFECTS + MUSIC", "MUSIC ONLY"};
constexpr const char* kHeads[] = {"SMALLEST", "SMALL", "DEFAULT", "LARGE", "LARGEST"};
constexpr const char* kNight[] = {"OFF", "LIGHT", "STRONG"};
constexpr const char* kColours[] = {"ORIGINAL", "CRT"};
constexpr const char* kAspects[] = {"AUTOMATIC", "4:3 (ORIGINAL)", "16:10", "16:9", "21:9", "32:9", "FIT TO WINDOW"};
constexpr uint32_t kAspectValues[] = {widescreen::kAuto, widescreen::k4x3,  widescreen::k16x10, widescreen::k16x9,
                                      widescreen::k21x9, widescreen::k32x9, widescreen::kWindow};
constexpr const char* kHud[] = {"SHOW", "HIDE"};
constexpr const char* kEdges[] = {"MIDDLE", "EDGES"};
constexpr const char* kStereo[] = {"OFF", "SIDE BY SIDE", "VR", "RED/CYAN"};
constexpr const char* kStereoDepth[] = {"LOWEST", "LOW", "MEDIUM", "HIGH", "HIGHEST"};
constexpr const char* kStereoPop[] = {"LOW", "MEDIUM", "HIGH"};
constexpr const char* kMeter[] = {"OFF", "FPS", "FPS + DETAILS", "FPS + GRAPH"};
constexpr uint32_t kMeterValues[] = {0, 3, 1, 2};
constexpr const char* kDistances[] = {"ORIGINAL", "X2", "X4", "X8"};

void Toggle(const char* label, bool& flag) {
    if (!panel::OptionRow(label, flag ? "ON" : "OFF")) return;
    flag = !flag;
    Save();
}

template <size_t N>
void Choice(const char* label, const char* const (&names)[N], uint32_t& value) {
    uint32_t now = std::min(value, uint32_t(N - 1));
    int step = panel::OptionRow(label, names[now]);
    if (!step) return;
    value = uint32_t(panel::Wrap(int(now), step, int(N)));
    Save();
}

// a row from lo to hi percent by inc; zero is taken off the number shown
void Percent(const char* label, uint32_t& value, uint32_t lo, uint32_t hi, uint32_t inc, int zero = 0) {
    int now = int(std::clamp(value, lo, hi));
    std::string text = std::to_string(now - zero) + "%";
    if (zero && now > zero) text = "+" + text;
    int step = panel::OptionRow(label, text.c_str());
    if (!step) return;
    value = uint32_t(panel::StepRange(now, int(lo), int(hi), int(inc), step));
    Save();
}

// one of two names for a flag
void Either(const char* label, const char* const (&names)[2], bool& flag) {
    uint32_t value = flag;
    Choice(label, names, value);
    if (bool(value) == flag) return;
    flag = value != 0;
    Save();
}

// a choice whose saved numbers are in another order than its names
template <size_t N>
void Listed(const char* label, const char* const (&names)[N], const uint32_t (&values)[N], uint32_t& value) {
    auto at = std::find(std::begin(values), std::end(values), value);
    int now = at == std::end(values) ? 0 : int(at - std::begin(values));
    int step = panel::OptionRow(label, names[now]);
    if (!step) return;
    value = values[panel::Wrap(now, step, int(N))];
    Save();
}

void DrawGameplay() {
    panel::Section("GENERAL");
    panel::SettingRow("PAUSE ON FOCUS LOSS");
    Percent("RUMBLE", g_options.vibration, 0, 100, 10);
    panel::Section("SKIPS");
    Toggle("SKIP LOGOS", g_options.skip_logos);
    panel::Section("CHEATS");
    Toggle("INVINCIBILITY", g_options.invincible);
    Toggle("INFINITE SPECIAL WEAPONS", g_options.full_weapons);
    Toggle("UNLOCK ALL MISSIONS", g_options.all_missions);
    panel::Section("SAVES");
    saves::DrawRows();
    panel::Section("STEAM");
    steam::DrawRows();
    panel::Section("LOGGING");
    Listed("FPS COUNTER", kMeter, kMeterValues, g_options.frame_meter);
    if (panel::ButtonRow("SHOW LOG")) {
        logx::Flush();
        shell::ShowFile(logx::Path());
    }
}

void RestoreGameplay() {
    const Options d;
    Get().pause_on_focus_loss = Settings{}.pause_on_focus_loss;
    g_options.vibration = d.vibration;
    g_options.skip_logos = d.skip_logos;
    g_options.invincible = d.invincible;
    g_options.full_weapons = d.full_weapons;
    g_options.all_missions = d.all_missions;
    g_options.save_backups = d.save_backups;
    g_options.frame_meter = d.frame_meter;
    Save();
}

// Presets: what they set is all in this function, the rest stays the player's
constexpr const char* kPresets[] = {"OG XBOX", "STEAM DECK", "MODERN"};

void UsePreset(uint32_t preset) {
    const Options d;
    Settings& s = Get();
    s.render_percent = Settings{}.render_percent;
    s.msaa = preset == 2 ? 4 : 0;
    s.aniso = preset == 2 ? 16 : preset == 1 ? 8 : 0;
    Options& o = g_options;
    o.aspect = preset == 0 ? uint32_t(widescreen::k4x3) : d.aspect;
    o.field_of_view = d.field_of_view;
    o.hud_edges = d.hud_edges;
    o.hide_hud = d.hide_hud;
    o.hud_size = preset == 1 ? 120 : d.hud_size;
    o.interpolation = preset == 2;  // does nothing up to 75 Hz
    o.smaa = preset == 2 ? 3 : preset == 1 ? 1 : d.smaa;
    o.temporal = d.temporal;
    o.bloom = d.bloom;
    o.occlusion = preset == 2 ? 1 : d.occlusion;
    o.sharpen = d.sharpen;
    o.motion_blur = d.motion_blur;
    o.crt_colours = d.crt_colours;
    o.brightness = d.brightness;
    o.contrast = d.contrast;
    o.gamma = d.gamma;
    o.saturation = d.saturation;
    o.stereo = d.stereo;
    o.draw_distance = preset == 2 ? 1 : d.draw_distance;
    Save();
}

void DrawPresets() {
    static uint32_t picked = 0;
    int step = panel::OptionRow("PRESET", kPresets[picked]);
    if (step) picked = uint32_t(panel::Wrap(int(picked), step, int(std::size(kPresets))));
    if (panel::ButtonRow("APPLY (PRESET)")) UsePreset(picked);
}

void DrawDisplay() {
    panel::Section("DISPLAY");
    DrawPresets();
    panel::SettingRow("MONITOR");
    panel::SettingRow("DISPLAY MODE");
    panel::SettingRow("RESOLUTION");
    panel::SettingRow("RENDER RESOLUTION");
    Listed("ASPECT RATIO", kAspects, kAspectValues, g_options.aspect);
    Percent("FIELD OF VIEW", g_options.field_of_view, 80, 150, 5);
    Toggle("FRAME INTERPOLATION", g_options.interpolation);
    panel::SettingRow("HDR OUTPUT", "HDR");
    panel::SettingRow("VERTICAL SYNC", "V-SYNC");
    Either("HUD", kHud, g_options.hide_hud);
    Percent("HUD SIZE", g_options.hud_size, 50, 150, 10);
    Either("HUD POSITION", kEdges, g_options.hud_edges);
    panel::SettingRow("COLOUR BLIND MODE", "COLOR BLIND MODE");
    Choice("3D", kStereo, g_options.stereo);
    Choice("3D DEPTH", kStereoDepth, g_options.stereo_depth);
    Choice("3D POP-OUT", kStereoPop, g_options.stereo_pop);
}

void DrawGraphics() {
    panel::Section("GRAPHICS");
    panel::SettingRow("RENDERER");
    Listed("EDGE SMOOTHING", kSmoothing, kSmoothingValues, g_options.smaa);
    panel::SettingRow("MSAA");
    Toggle("TEMPORAL SMOOTHING", g_options.temporal);
    Choice("AMBIENT OCCLUSION", kLevels, g_options.occlusion);
    panel::SettingRow("ANISOTROPIC FILTERING");
    Choice("BLOOM", kLevels, g_options.bloom);
    Choice("MOTION BLUR", kLevels, g_options.motion_blur);
    Choice("SHARPENING", kLevels, g_options.sharpen);
    Choice("DRAW DISTANCE", kDistances, g_options.draw_distance);
    panel::SettingRow("WHILE A SHADER IS BUILT");
}

void DrawTextures() {
    panel::Section("TEXTURES");
    panel::SettingRow("TEXTURE REPLACEMENT", "CUSTOM TEXTURES");
    panel::SettingRow("TEXTURE DUMPING");
    panel::SettingRow("DUMP FORMAT");
}

void DrawPicture() {
    panel::Section("PICTURE");
    Either("COLORS", kColours, g_options.crt_colours);
    Percent("BRIGHTNESS", g_options.brightness, 0, 100, 5, 50);
    Percent("CONTRAST", g_options.contrast, 50, 150, 5);
    Percent("GAMMA", g_options.gamma, 50, 200, 5);
    Percent("SATURATION", g_options.saturation, 0, 200, 5);
}

void DrawVisual() {
    DrawDisplay();
    DrawGraphics();
    DrawTextures();
    DrawPicture();
}

void RestoreVisual() {
    const Options d;
    Options& o = g_options;
    o.aspect = d.aspect;
    o.field_of_view = d.field_of_view;
    o.hide_hud = d.hide_hud;
    o.hud_size = d.hud_size;
    o.hud_edges = d.hud_edges;
    o.interpolation = d.interpolation;
    o.stereo = d.stereo;
    o.stereo_depth = d.stereo_depth;
    o.stereo_pop = d.stereo_pop;
    o.smaa = d.smaa;
    o.temporal = d.temporal;
    o.occlusion = d.occlusion;
    o.bloom = d.bloom;
    o.motion_blur = d.motion_blur;
    o.sharpen = d.sharpen;
    o.draw_distance = d.draw_distance;
    o.crt_colours = d.crt_colours;
    o.brightness = d.brightness;
    o.contrast = d.contrast;
    o.gamma = d.gamma;
    o.saturation = d.saturation;
    panel::RestoreVideo();  // saves these too
}

void DrawAudio() {
    panel::Section("SOUND");
    panel::SettingRow("AUDIO MODE");
    Percent("MASTER VOLUME", g_options.master_volume, 0, 100, 5);
    Percent("MUSIC VOLUME", g_options.music_volume, 0, 100, 5);
    Percent("EFFECTS VOLUME", g_options.effects_volume, 0, 100, 5);
    Percent("VOICE VOLUME", g_options.voice_volume, 0, 100, 5);
    Percent("MOVIE VOLUME", g_options.movie_volume, 0, 100, 5);
    Choice("3D SOUND HEAD SIZE", kHeads, g_options.head_size);
    Choice("NIGHT MODE", kNight, g_options.night_mode);
    Choice("SUB BOOST (STEREO)", kSubBass, g_options.sub_bass);
}

void RestoreAudio() {
    const Options d;
    Get().audio_output = Settings{}.audio_output;
    audio::SetOutputMode(Get().audio_output);
    g_options.master_volume = d.master_volume;
    g_options.music_volume = d.music_volume;
    g_options.effects_volume = d.effects_volume;
    g_options.voice_volume = d.voice_volume;
    g_options.movie_volume = d.movie_volume;
    g_options.head_size = d.head_size;
    g_options.night_mode = d.night_mode;
    g_options.sub_bass = d.sub_bass;
    Save();
}

}  // namespace

void options::AddToPanel() {
    panel::SetSettingsPage({"VISUAL", DrawVisual, RestoreVisual, nullptr, nullptr, nullptr});
    panel::AddTab({"AUDIO", DrawAudio, RestoreAudio});
    panel::AddTab({"GAMEPLAY", DrawGameplay, RestoreGameplay});
    controls::AddToPanel();
}

void options::Rumble(int port, uint16_t& left, uint16_t& right) {
    if (port == 0 && g_options.all_pads_first) {
        for (int p = 1; p < 4; p++) input::Rumble(p, left, right);
    }
    uint32_t percent = std::min(g_options.vibration, 100u);
    left = uint16_t(left * percent / 100);
    right = uint16_t(right * percent / 100);
}
