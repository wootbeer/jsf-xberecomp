#pragma once
#include "gpu/render_hooks.h"

// F2 saves the picture as a PNG in the screenshots folder beside the program, as large as it is drawn and without the
// panel or the frame rate.
namespace screenshot {
bool Key(uint32_t msg, uintptr_t wp, intptr_t lp);  // window thread; true when it was F2
void Reset();                                       // the renderer dropped every picture
void Shown(gpu::RenderContext& ctx, gpu::Picture& p);  // render thread, the finished frame
bool Wanted();
void Draw();  // inside the ImGui frame: what became of it
}
