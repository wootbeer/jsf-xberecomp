# Bring-up, run by run

## Runs on Windows (owner)

- 1-7: built; layout, then missing indirect functions ([functions]), then
  the vertical blank, filled one per run; release logs were empty.
- 8-10: device, movies, attract demo; crashes from the 2048x1024 D16 shadow
  map sized at 4 bytes a texel, and its Data 0 color surface becoming a
  target over the game's memory (changes 5, 6). First picture.
- 11-12: every draw had color write mask 0: D3D_InitDefaultState (0x22CE80)
  was unmapped. Mapped.
- 13: menus and HUD draw. The mission's world goes missing as draws, not as
  pixels (85 a frame, then the HUD's 36-42); a title-screen capture lacked
  its background tiles. The CRT's x87 math branches on a flag its helper
  (0x207971) returns, not carried across ret: cos, sin, sqrt, tan, log,
  log10 mapped to host math.
- 14: upstream 5634254, plus crt_pow, stream GetStatus,
  SetVertexShaderConstant, GetBackBuffer, GetDepthStencilSurface, IsBusy
  and the HRTF tables. **Playable**: backgrounds, attract demo, missions and
  sound effects right (owner); seven minutes, 60 fps in play, clean exit. Not known which of this and the CRT math fixed the world.
  XInputGetCapabilities (0x280984) is a false match: left at 0.
