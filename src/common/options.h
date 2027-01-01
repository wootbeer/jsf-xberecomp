#pragma once
#include <cstdint>

// What F10 adds for Jedi Starfighter, kept in the settings file. The game starts as the original, but for its shape.
struct Options {
    // display
    uint32_t aspect = 0;  // widescreen::Aspect
    uint32_t field_of_view = 100;  // percent of the original's, across and up, in play
    bool hud_edges = false;        // the corner panels against the wide screen's sides
    bool hide_hud = false;         // in play
    uint32_t hud_size = 100;       // percent, about the side each piece keeps to
    bool interpolation = false;    // pictures between the game's frames
    uint32_t frame_meter = 0;      // 0 off, 1 with details, 2 a graph too, 3 the pictures a second alone
    uint32_t stereo = 0;           // 3D: 0 off, 1 side by side, 2 the same for VR viewers, 3 red and cyan glasses
    uint32_t stereo_depth = 2;     // 0 the least to 4
    uint32_t stereo_pop = 1;       // 0 to 2: how much comes out of the screen
    // picture
    static constexpr uint32_t kFxaa = 5;
    uint32_t smaa = 0;         // 0 off, 1 low to 4 ultra, or kFxaa
    bool temporal = false;     // frames added up, against shimmer
    uint32_t bloom = 0;        // 0 off, 1 low, 2 high; so are the three below
    uint32_t occlusion = 0;    // corners darkened
    uint32_t sharpen = 0;
    uint32_t motion_blur = 0;
    bool crt_colours = false;  // darker midtones, as a TV's
    uint32_t brightness = 50;  // percent, 50 the original, 0 to 100
    uint32_t contrast = 100;   // 50 to 150
    uint32_t gamma = 100;      // 50 to 200, more is brighter midtones
    uint32_t saturation = 100;  // 0 to 200
    uint32_t draw_distance = 0;    // 0 the original, else 2 to the power of it times as far, up to 8
    // sound
    uint32_t master_volume = 100;  // percent, as the four below
    uint32_t music_volume = 100;
    uint32_t voice_volume = 100;
    uint32_t movie_volume = 100;   // movies and scenes
    uint32_t effects_volume = 100;
    uint32_t sub_bass = 0;   // the bass lifted in the stereo mix: 0 off, 1 all but the music's, 2 all, 3 the music's
    uint32_t head_size = 2;  // 0 smallest to 4 largest, 2 the original's
    uint32_t night_mode = 0;  // loud and quiet evened out: 0 off, 1 light, 2 strong
    // controls
    uint32_t vibration = 100;      // percent
    uint32_t keyboard_player = 1;  // the player the keyboard and mouse play, 0 none
    bool all_pads_first = false;   // every controller plays player 1
    bool mouse_steers = false;
    uint32_t mouse_speed = 100;  // percent, 10 to 400
    uint32_t pointer = 0;        // the mouse pointer over the game: 0 hides when still, 1 hidden, 2 shown
    uint32_t stick_dead = 0;     // percent of the way a controller's sticks do nothing at first, 0 the game's own
    // gameplay
    bool skip_logos = false;
    bool invincible = false;
    bool full_weapons = false;  // the special weapons and force powers charged again as they are used
    bool all_missions = false;  // to choose from; the save keeps the ones earned
    bool save_backups = true;   // the saves copied at each start
};
inline Options g_options;

namespace options {
void AddToPanel();  // from GameInfo::init
void Rumble(int port, uint16_t& left, uint16_t& right);
}
