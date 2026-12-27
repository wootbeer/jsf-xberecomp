#pragma once
#include <cstdint>

// The volumes and night mode (F10). A sound's kind is known by where in the game's code it was made.
namespace sound {
void Start();  // from GameInfo::init
// a slider's percent as a gain, squared so it feels even
float SliderGain(uint32_t percent);
}
