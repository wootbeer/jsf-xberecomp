#pragma once
#include "xdk/hle.h"

// F10's cheats. Nothing of them goes into a save.
namespace cheats {
void Step(X86Context& ctx);  // the game's thread, after each of its frames
void Loading();              // the loading bar moved
}
