#include "app/app.h"
#include "app/panel.h"
#include "common/interpolation.h"
#include "common/widescreen.h"

namespace {

void Init() {
    widescreen::Init();
    interpolation::Init();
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
    .options = {{"aspect", nullptr, &widescreen::g_aspect}, {"hud_edges", &widescreen::g_hud_edges, nullptr},
                {"interpolation", &interpolation::g_on, nullptr}},
    .load = nullptr,                      // reads more from the settings file's toml::table
    .save = nullptr,                      // writes more into it
    .init = Init,                         // after the settings load, before the window and boot
    .loaded = nullptr,                    // image in memory, before its entry point runs
    .window = nullptr,                    // the game window is up
    .message = app::panel::Message,       // window messages first; true takes one
    .ui = app::panel::Draw,               // ImGui drawing each frame, the settings panel on F10
    .pad = app::panel::Pad,               // changes a polled pad
    .rumble = nullptr,                    // changes a rumble before it is set
    .frame_aspect = widescreen::FrameAspect,  // the shape the frame is shown at
    .title_frame_rate = true,             // locked to the game's own 60: its speed is not proven above it
};
