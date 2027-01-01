# State

## Base

- `sdk/`: Xbox XBE Recomp at upstream commit 204eb0e (SDK_VERSION 0.1.0),
  its `templates/` left out. To update: merge upstream onto a commit of the
  old base with our `sdk/` laid over it, then re-run `xbe_symbols` and
  compare with `config/game.toml`.
- Upstream now has 4361's layout and signatures (from Burnout). Its layout
  agrees with every value we had proven here, and its 10 further ones were
  checked in this game too; its signatures contradict no address in our
  config. Its render-state numbering replaced ours.
- Since 5698638 upstream carries flags across call and ret (the CRT's 0x207971, run 13); our
  host math symbols stay. Its scanner contradicts nothing in our config, but
  still offers the false XInputGetCapabilities: `build.bat` here does not
  rescan. Code the game reaches unrecompiled goes to `config/missed.txt`
  (ignored by git) and `build.bat` builds again: move it to [functions].
- The game is locked to 60 (`title_frame_rate`), with no MAX FRAME RATE row.
- Changes to `sdk/` (to send upstream):
  1. `runtime/cpu/x86_ops.h`: off Windows, replaceable functions are weak
     aliases and host symbols visible. No change on Windows.
  2. `runtime/xdk/d3d8.cpp`: bring-up log lines (device created, the first
     three Swaps, the vertical blank for ten seconds). Drop once playable.
  3. `runtime/core/log.cpp`: `XBE_VERBOSE` set, a release build writes Info
     and Warn lines too.
  4. `runtime/gpu/texture.cpp`: Describe rejects and logs a texture running
     past physical memory.
  5. `runtime/gpu/backend_common.cpp`: MemSig hashes only up to the end of
     physical memory, and logs it.
  6. `runtime/gpu/backend_common.*`, the three renderers: a color surface
     with Data 0 (JSF's shadow pass) gets no color target; a D16/F16 depth
     target is 2 bytes a texel in guest memory (was 4).
  7. `runtime/gpu/render_hooks.h`, `runtime/xdk/d3d8.cpp`: a render hook,
     TitleCall, is told what range of vertices a draw takes.
  8. `runtime/gpu/render_thread.cpp`, `render_hooks.h`: ReplayRate and the
     hooks after it: the last whole frame's commands are kept, and drawn
     again for pictures between frames. `app/main.cpp`: RefreshRate is public.
  9. `runtime/kernel/files.cpp`: small reads of the game's files come from a
     block read ahead.
  10. `runtime/xdk/d3d8.cpp`: draws from a vertex buffer locked 8 times or
     more a frame read a copy, so its locks wait for nothing. A copy in the
     ring of DrawVerticesUP never lies across its two halves (upstream bug:
     its start could be written again too early).
  11. Concept of Love's `toolkit/sdk` merged (same upstream): shaders and
     pipelines kept between runs, spatial sound and 7.1 (AUDIO MODE), two
     eyes, passes of a game's own (RunPass), sound level and mix hooks,
     panel tabs. Its panel of 1 January 2027 too (`app/panel.*`): larger, text
     buttons, bare arrows, SettingRow. Ours alone: without a game's font,
     ImGui's is shown at whole multiples, or it blurs.
  12. `runtime/xdk/dsound.cpp`: a stream's creator is given to the level hook
     too, not a buffer's alone. TapCreator / Tapped: what one creator's sounds
     add to the front speakers, for the mix hook.
  13. Concept of Love's newer pacing (its `toolkit/sdk` at 5b7d053):
     `gpu/display_clock.*` measures the display's real times, the render
     thread places the pictures between on them, at an even share of the rate
     when the GPU can't do them all, and gives way to the game's frames;
     replays assemble no vertices again. WHILE A SHADER IS BUILT is SHOW at
     first.
  14. `gpu/state.h`, `render_thread.cpp`, `vertex.cpp`: a vertex buffer the
     render thread reads from a copy keeps its own place in Assembled::mesh.
     The copy's changes each frame, so interpolation found no partner for it
     (the health bars, once changed, ran ahead of their marker).

## Loading and menu speed (not yet run on Windows)

- From run 14's log: 9.4 s on `common.pak` at the start, read a byte at a
  time (jsfrecomp counted 473,000 reads); a mission's load about 5 s, at 13
  to 22 fps; the mission menus at 13 to 25 fps, waiting for the render
  thread at each of 5,000 draws (one vertex buffer for all Flash shapes).
- Changes 9 and 10, and `src/game/hooks.cpp`: the loading bar (0x74E32)
  drew a frame, waiting for the display, at each hundredth; now at most 20 a
  second.

## Widescreen (jsfrecomp's design; seen in a mission by the owner)

- `src/common/widescreen.cpp` changes the draws, on the title's thread;
  `src/game/widescreen_hooks.cpp` the culling, the target markers' edge
  test, and the end of the frame. The frame stays 640x480 and is shown
  wide: 3D gets a wider view, HUD pieces are narrowed about the middle (or
  the screen's sides), full-width 2D stretches, menus and movies are 4:3.
- F10, VISUAL: ASPECT RATIO (automatic, fixed shapes, or the window's), FIELD
  OF VIEW, HUD, HUD SIZE, HUD POSITION.
- What a frame is (play, a screen over play, a menu) is known from the one
  before. A screen that opens over play is also known within its first frame,
  once its panel is drawn (the pause buttons jumped to the sides for a frame).
- Target markers past the 4:3 sides (not yet run on Windows): the HUD camera's
  culling (0x16B3F from 0x2F61E) keeps a bracket still in the wide picture; an
  arrow is known where the game shows it (0x1219BD from 0x122432), bracket or
  not, and the parts of its model with it (children +0x14, world place +0x38).
  The arcs +0x88/+0x8C go with the bracket, +0x90/+0x94 with the arrow.
- The target's name (a CTextField, one node a string) goes with the display
  below it. A marker is never the frame of the 3D ship drawn in that display.
- Text (`src/game/text.cpp`): the engine's text builder, 0x12C3B, makes each
  letter as high as its cell in the font's texture; its bottom half texel is
  left out (at high resolution the accents a row below showed as lines).
- Known, as in jsfrecomp: the sun's glow goes out near the wide screen's
  sides, as the game takes it for off its 4:3 screen.

## Frame interpolation (not yet run on Windows)

- F10: FRAME INTERPOLATION, off by default. On a display over 75 Hz the
  game stays at 60 and its last frame is drawn again at the display's rate
  (change 8), into targets of its own, with matrices blended from the frame
  before's by `src/common/interpolation.cpp`. Up to a frame later on screen.
- Blended per matrix (object), not per draw: fixed function's, or c150-c153,
  the position rows of all 12 vertex programs. An object with no clear
  partner, or that jumped, follows the camera only. One thrown across the
  screen by a change of view is not blended. Not blended: the shadow
  map, pretransformed 2D, vertices the game moves itself (particles).
- Checked on Linux with simulated scenes and a dummy renderer: placing,
  pacing at 120 to 240, and that the game keeps 60 when replays are too slow
  (they get only the render thread's free time). F3 captures turn it off.
- The game draws its shadow map every other frame only (`0x22829`). With
  replays its frames draw into two copies by turns, and a picture samples the
  one its own frame had, which the next frame then can't be drawing over
  (walls flickered). A replay doesn't draw the map again, unless the frame
  drew it more than once.
- With change 13 a picture may be up to a quarter of a frame before or after
  the two it is made of (`kBeyond`). Zooms were blended already, as the
  projection is in the matrices.

## From Concept of Love (written and checked on Linux, not yet run on Windows)

All off, or as the original, at first; F10. `src/common/options.h` has them.
The pages' order and names (`options.cpp`) are Concept of Love's: keep them
alike.

- Picture (`picture.cpp` calls the rest): FXAA and SMAA, sharpening, colours,
  bloom (`look.cpp`); occlusion, motion blur, temporal smoothing
  (`scene.cpp`), run where the 3D ends and the HUD begins. The log's
  widescreen lines say how often the 3D ended and how many 3D draws came
  after: many "draws after" would mean the end is found too early.
- 3D (`stereo.cpp`, `Interpolator::MoveEye`): the screen is at the nearest
  moving thing about the middle. Pretransformed 2D (glows) stays flat.
- `src/game/view.cpp`: field of view and draw distance, at the engine's
  camera setup (0x27113), for large views only.
  Draw distance also stretches the levels of detail (0x2F047): past its last
  one a node, a square of land too, is not drawn. ORIGINAL keeps the game's.
- The bombing reticle (CBombingPip, 0x130CC4) is where a bomb would land,
  drawn with the HUD: over the ship when low is the game's own.
- `src/game/cheats.cpp`: the ships are the engine's objects `_player` and
  `_player2`; INVINCIBILITY is its script line, SPECIAL WEAPONS its
  RechargeWeapons. UNLOCK ALL MISSIONS answers the mission list's scripts alone, never the save; with it
  "next mission" is the last one.
- SKIP LOGOS: state 2 to 3 of 0x6FC42, as a press on the controller.
- SUB BOOST (`sound.cpp`), for stereo only: the bass of the effects, of all,
  or of the music, which is what the stream made at 0x187546 adds to the front
  pair. 3D SOUND HEAD SIZE scales the HRTF's delays and colour.
- Shaders built at the first start: `src/common/shader_list.inc` is **empty
  until recorded**: play on VULKAN, MSAA off, with `XBE_SHADER_LIST=file` set,
  then `tools/shader_list.py file`. Lines are settings and offsets alone.
- Volumes by what made the sound (`sound.cpp`): streams at 0x187280's four
  calls, Bink's buffer, the rest effects.
- Controls, screenshots (F2), save backups, Add to Steam, `tools/package.py`.
- Not brought over: what the owner left out: sun shafts, photo
  mode, music, mods, netplay, rim light, soft shadows and the like.

## What works (checked on Linux, in a cloud session)

- `xbe_symbols` and `xbe_recomp` build and run; 21,118 functions, 2.2 s; the
  64 generated partitions compile. The runtime compiles under MinGW headers
  with the same errors as upstream's own (headers MinGW lacks).

## Runs on Windows (owner)

Playable since run 14: menus, attract demo, missions, sound (`docs/archive/bring-up.md`).

## To do, in order

1. Owner: play on through the campaign; F3 captures (which now also list
   skipped draws and why) at anything wrong, F4 captures sound.
2. Send our `sdk/` changes upstream; drop the bring-up log lines (change 2).
3. Owner: loading and menu speed, the pause menu, frame interpolation, then
   the options from Concept of Love, one at a time.
4. Owner: a shader recording, above.
5. Other systems: decide whether the port is worth it against jsfrecomp.
6. Effects 2 to 5 of the DSP image are not reproduced (log); listen for it.
   Symbols still 0 are networking, or not called by the game.
