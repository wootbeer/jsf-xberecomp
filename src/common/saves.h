#pragma once

// Copies of the game's saves in save_backups beside the program, and going back to one (F10, GAMEPLAY). One is made at
// each start where the saves have changed since the last; the kKept newest stay.
namespace saves {
void Start();  // from GameInfo::init, before the game's hard disk is in use
void DrawRows();
void Step();  // the game's thread: starts the program again to go back to a copy
}
