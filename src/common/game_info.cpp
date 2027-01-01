#include <array>

#include "app/app.h"
#include "app/panel.h"
#include "common/controls.h"
#include "common/meter.h"
#include "common/options.h"
#include "common/saves.h"
#include "common/screenshot.h"
#include "common/shader_list.inc"
#include "common/sound.h"
#include "common/widescreen.h"

namespace {

void Init() {
    widescreen::Init();
    options::AddToPanel();
    saves::Start();
    sound::Start();
}

void Ui(double fps) {
    app::panel::Draw(fps);  // first: it sets the text's size
    meter::Draw();
    screenshot::Draw();
}

}  // namespace

// what the runtime asks of the game; strings must be set, hooks may stay null
const app::GameInfo app::kGame = {
    .title = L"Star Wars Jedi Starfighter",               // window and splash
    .short_title = L"Jedi Starfighter",               // message boxes
    .name = L"JediStarfighter",                      // window classes, crash dumps, handover event
    .log = "jedistarfighter",                        // log file prefix
    .settings = "settings.toml",          // settings file beside the exe
    .splash = L"splash",                  // optional splash.png or splash.bmp beside the exe
    .missing = L"Put the game in the assets folder: its disc image (.iso), or default.xbe with its folders beside it.",
    .images = {{"default.xbe", "JediStarfighter"}},  // each recompiled xbe and its exe, for title launches
    // game settings kept in the settings file
    .options = {{"aspect", nullptr, &g_options.aspect},
                {"hud_edges", &g_options.hud_edges, nullptr},
                {"interpolation", &g_options.interpolation, nullptr},
                {"field_of_view", nullptr, &g_options.field_of_view},
                {"hide_hud", &g_options.hide_hud, nullptr},
                {"hud_size", nullptr, &g_options.hud_size},
                {"frame_meter", nullptr, &g_options.frame_meter},
                {"stereo", nullptr, &g_options.stereo},
                {"stereo_depth", nullptr, &g_options.stereo_depth},
                {"stereo_pop", nullptr, &g_options.stereo_pop},
                {"smaa", nullptr, &g_options.smaa},
                {"temporal_smoothing", &g_options.temporal, nullptr},
                {"bloom", nullptr, &g_options.bloom},
                {"ambient_occlusion", nullptr, &g_options.occlusion},
                {"sharpen", nullptr, &g_options.sharpen},
                {"motion_blur", nullptr, &g_options.motion_blur},
                {"crt_colours", &g_options.crt_colours, nullptr},
                {"brightness", nullptr, &g_options.brightness},
                {"contrast", nullptr, &g_options.contrast},
                {"gamma", nullptr, &g_options.gamma},
                {"saturation", nullptr, &g_options.saturation},
                {"draw_distance", nullptr, &g_options.draw_distance},
                {"master_volume", nullptr, &g_options.master_volume},
                {"music_volume", nullptr, &g_options.music_volume},
                {"voice_volume", nullptr, &g_options.voice_volume},
                {"effects_volume", nullptr, &g_options.effects_volume},
                {"movie_volume", nullptr, &g_options.movie_volume},
                {"sub_bass", nullptr, &g_options.sub_bass},
                {"head_size", nullptr, &g_options.head_size},
                {"night_mode", nullptr, &g_options.night_mode},
                {"vibration", nullptr, &g_options.vibration},
                {"keyboard_player", nullptr, &g_options.keyboard_player},
                {"all_pads_first", &g_options.all_pads_first, nullptr},
                {"mouse_steers", &g_options.mouse_steers, nullptr},
                {"mouse_speed", nullptr, &g_options.mouse_speed},
                {"pointer", nullptr, &g_options.pointer},
                {"stick_dead_zone", nullptr, &g_options.stick_dead},
                {"skip_logos", &g_options.skip_logos, nullptr},
                {"invincible", &g_options.invincible, nullptr},
                {"full_weapons", &g_options.full_weapons, nullptr},
                {"all_missions", &g_options.all_missions, nullptr},
                {"save_backups", &g_options.save_backups, nullptr}},
    .shader_list = kShaderLines,
    // the first of its vertex programs; its pixel shaders follow the last
    .shaders_at = [] { return uint32_t(0x002E7430); },
    .load = controls::Load,                 // reads more from the settings file's toml::table
    .save = controls::Save,                 // writes more into it
    .init = Init,                         // after the settings load, before the window and boot
    .loaded = nullptr,                    // image in memory, before its entry point runs
    .window = controls::Window,             // the game window is up
    .message = controls::Message,         // window messages first; true takes one
    .ui = Ui,                             // ImGui drawing each frame, the settings panel on F10
    .pad = controls::Pad,                 // changes a polled pad
    .rumble = options::Rumble,            // changes a rumble before it is set
    .frame_aspect = widescreen::FrameAspect,  // the shape the frame is shown at
    .title_frame_rate = true,             // locked to the game's own 60: its speed is not proven above it
    .own_counter = true,                  // ours, which knows of interpolation
    .own_players = true,                  // CONTROLS
};
