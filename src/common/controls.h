#pragma once
#include <cstdint>

#include "core/input.h"

// The keyboard and the mouse as a controller, the buttons' bindings, and F10's CONTROLS tab.
namespace controls {

// GameInfo's
void Load(const void* table);
void Save(void* table);
void Window(void* hwnd);
bool Message(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp, intptr_t* result);  // the panel's too
void Pad(int port, input::Pad& pad);                                                  // the panel's too

void AddToPanel();
void Frame();  // a frame was drawn, on the game's thread

}  // namespace controls
