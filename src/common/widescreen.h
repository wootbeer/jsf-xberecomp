#pragma once
#include <cstdint>

// Widescreen. The game is 4:3 throughout. Its frame keeps its size and is shown at the wide shape, so everything drawn
// into it is stretched by 1 / Squeeze(): the 3D views are drawn that much wider, the HUD and the rest of the 2D that
// much narrower. widescreen.cpp changes the draws, src/game/widescreen_hooks.cpp what the game works out itself.
namespace widescreen {

enum Aspect : uint32_t { kAuto, k4x3, k16x9, k21x9, kAspects };

// settings
extern uint32_t g_aspect;
extern bool g_hud_edges;  // the corner panels against the wide screen's sides

void Init();          // GameInfo::init
float FrameAspect();  // GameInfo::frame_aspect, on the title's thread as it presents a frame

// from the game's hooks, on its own threads

float Squeeze();  // how much narrower a 4:3 picture's x is in the wide frame, 1 while 4:3 is shown
void EndFrame();  // after a Swap
// a scene node was given a place
void NodePlaced(uint32_t node, float x, float y, float z);
// a target's marker is about to be tested against the screen's edges
void MarkerSeen(uint32_t marker);
// that marker gets its arrow to a target off the screen
void ArrowSeen(uint32_t node);

}  // namespace widescreen
