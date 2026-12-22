# State

## Base

- `sdk/`: Xbox XBE Recomp at upstream commit 9fe39bb (SDK_VERSION 0.1.0).
- Changes to `sdk/` (to send upstream):
  1. `runtime/cpu/x86_ops.h`: off Windows, replaceable functions are weak
     aliases (Windows uses `/alternatename`) and host symbols use default
     visibility. No change on Windows.
  2. `xdk/4361/layout.toml`: new, partial (below).
  3. `runtime/xdk/layout.h`, `runtime/xdk/d3d8.cpp`: layout keys
     `RenderState_Deferred`, `RenderState_Complex`, `RenderState_NoSampleAlpha`
     for an XDK numbering render states unlike 4831; the runtime keeps 4831's
     inside and maps where it reads or writes the title's D3D__RenderState.
     Unset (every other build), nothing changes.
  4. `runtime/xdk/d3d8.cpp`: bring-up log lines (device created, the first
     three Swaps, the vertical blank's count, swaps and callback once a
     second for ten seconds). Drop once the game shows a picture.
  5. `runtime/core/log.cpp`: `XBE_VERBOSE` set, a release build writes
     Info and Warn lines too (it writes only Report and Error otherwise,
     which is why run 6's log was empty).
  6. `runtime/gpu/texture.cpp`: Describe rejects (and logs, as an error,
     the first 16) a texture whose data runs past physical memory or
     starts in the unmapped space after it; its callers skip it.
  7. `runtime/gpu/backend_common.cpp`: MemSig hashes a block running past
     physical memory up to its end only, and logs it (16, as errors).
  8. `runtime/gpu/backend_common.*`, `d3d12.cpp`, `d3d11.cpp`,
     `vulkan.cpp`: a color surface with Data 0 (no memory, depth only:
     JSF's shadow pass) gets no color target; a depth target's guest size
     is 2 bytes a texel for D16/F16 formats (was always 4).

## What works (checked on Linux, in a cloud session)

- `xbe_symbols` and `xbe_recomp` build and run on Linux unchanged.
- `xbe_symbols` with the 4831 signatures found 73 of 248 functions and 6 of
  13 data; XbSymbolDatabase (run on the XBE) filled 57 functions and 3 data.
  `XInputGetCapabilities` was dropped (the 4831 match sat away from XInput).
- `xbe_recomp` on the game: 21,112 functions, 2.2 s.
- All 64 generated partitions compile with clang on Linux (with change 1)
  and link into one shared object needing ~35 runtime symbols.
- Run 1 on Windows (owner): built, started, stopped at the XPP layout
  (now filled). Run 2: built the game code on first start, stopped at
  D3D_SimpleRenderStateEncode (now filled, with the render-state numbering).
  Run 3: D3D12 and audio up, black screen, crashed in the original
  IDirectSoundBuffer_SetDopplerFactor on a host buffer (now mapped).
  Run 4: past that; trapped on an indirect call to 0xC710C, a virtual
  function the analysis missed. Added with 5 more well-evidenced entries
  ([functions], reasons there). More such misses may come one per run: of
  jsfrecomp's functions not found here, those stored as pointers in data
  were checked (642, nearly all mid-function branch targets, not added).
  Run 5: no crash, sound and input, black screen. VBlankCount was unknown,
  so the runtime never ran the vertical blank (count, event, the game's
  callback); jsfrecomp: the game is paced on vblanks. Now filled.
  Run 6: still black, no perf lines (XBE_PERF logs only on a present: not
  set, or no Swap). Change 4 added to tell.
  Run 7: no new lines at all: release logs drop Info. Change 5. Sound
  starts at 21.7 s, nothing after for a minute; the device is never
  created (jsfrecomp: lec.reg, commline.txt, resource.pak, english.pak are
  opened before CreateDevice, from 0x22314).
  Run 8 (XBE_VERBOSE): device created, 110 swaps by 8 s, both intro
  movies, then the attract demo loads (dialog, spacedemo.wav) and it
  crashes on a host thread (no guest exception line). MakeSpace from
  0x228E7D: D3DVertexBuffer_Lock (0x228E60, ret 0x14) pushing 0x1710;
  its D3D_BlockOnNonSurfaceResource (0x22CC70) now mapped.
  Run 8's dump: a host thread crashed in MemSig hashing a bound texture's
  64-byte sample at guest 0x8400A761, past the 64 MB. Change 6 skips such
  a texture and logs its header, to find out what it is.
  Run 9: blue screen after the movies (first picture), then the same
  crash at the same 0x8400A761, with no texture logged: it is a render
  target or surface. Change 7 guards MemSig itself and logs the block.
  Run 10: picture! Attract demo flickers (whole objects missing in every
  other frame), the menu works, in a mission the world is black under a
  drawn HUD. Log: 8388608 bytes at 0x8386C000, the 2048x1024 LIN_D16
  shadow map sized at 4 bytes a texel. The shadow pass's color surface
  has Data 0 (jsfrecomp): it became a 2048x1024 color target at
  0x80000000, over the game's own memory. Change 8.
  Run 11-12: change 8 caught only the shadow surface (B0024EC0). Run 12's
  F3 captures: every draw has color write mask 0 (Bink frame drawn from a
  good texture, menu left at its clear color). D3D_InitDefaultState
  (0x22CE80, called by CDevice::Init 0x22D5A0) was unmapped, since 4831's
  signature does not match, so no default states, ColorWriteEnable
  included, were ever set. Mapped in the config. Sound effects missing
  (voices and music play): next, after the picture.
  Run 13: menus and HUD draw. The mission's world is missing as draws, not
  as pixels: about 85 draws a frame, then 36-42 (the HUD alone) once it is
  black; a title-screen capture had its background tiles missing too.
  The CRT's x87 math branches on the flag its argument helper (0x207971)
  returns, which recompiled code does not carry across ret: only asin
  and acos were mapped to the runtime's host math. Now also cos, sin,
  sqrt, tan, log, log10 (bodies found by their shared opening, each
  entered as asin is). atan and pow (body 0x20547C, two arguments): not
  yet.
- Library entry points the game calls directly, checked: DSOUND all mapped
  now; D3D and XAPI ones left unmapped are ones the runtime does not
  replace (they run on guest objects; the runtime reads their pushes).

## To do, in order

1. Owner: first Windows build and run; send the log.
2. XDK 4361 differences the runtime assumes away:
   - Render states: done (change 3). 4361: simple 0-81, deferred 82-116
     (4831's 92-126), complex 117-145 (4831's - 19, no SampleAlpha, then
     - 20); each complex setter's store checked. Texture-stage states number
     as 4831 (jsfrecomp renders with ColorOp 12, TexCoordIndex 28).
   - `layout.toml`: 39 values proven, plus the 3 render-state keys (each with its address). Still
     unknown: Flags (Begin/End, not mapped), BackBufferScale, AutoDepth,
     DisplayFlags (0x2454; the runtime writes 4831's mode bits there, not
     proven for 4361), Field (0x2474, unused), PixelShader_Definition.
   - 122 symbols still 0 (most are networking and Xbox Live, likely never
     called; Bink, DirectSound, some D3D, CRT math matter).
3. (`D3D_SimpleRenderStateEncode` 0x282E80, indexed from state 0: done.)
4. Then: signatures for 4361 (`xbe_symbols --sign`) so `build.bat` makes the
   config itself; widescreen, as jsfrecomp does.
