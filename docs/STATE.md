# State

## Base

- `sdk/`: Xbox XBE Recomp at upstream commit 9fe39bb (SDK_VERSION 0.1.0).
- Changes to `sdk/` (to send upstream):
  1. `runtime/cpu/x86_ops.h`: off Windows, replaceable functions are weak
     aliases (Windows uses `/alternatename`) and host symbols use default
     visibility. No change on Windows.
  2. `xdk/4361/layout.toml`: new, partial (below).

## What works (checked on Linux, in a cloud session)

- `xbe_symbols` and `xbe_recomp` build and run on Linux unchanged.
- `xbe_symbols` with the 4831 signatures found 73 of 248 functions and 6 of
  13 data; XbSymbolDatabase (run on the XBE) filled 57 functions and 3 data.
  `XInputGetCapabilities` was dropped (the 4831 match sat away from XInput).
- `xbe_recomp` on the game: 21,112 functions, 2.2 s.
- All 64 generated partitions compile with clang on Linux (with change 1)
  and link into one shared object needing ~35 runtime symbols.
- Run 1 on Windows (owner): built, started, stopped at the XPP layout
  (now filled).

## To do, in order

1. Owner: first Windows build and run; send the log.
2. XDK 4361 differences the runtime assumes away:
   - Render-state numbering: `runtime/gpu/state.h` has 4831's (deferred
     from 92, complex from 136). 4361's is 4134's (jsfrecomp notes: deferred
     Orta's - 10, complex Orta's - 19): needs a per-build table.
   - `layout.toml`: 30 values proven (each with its address). Still
     unknown, trapping when first needed (the log names them): ZScale,
     SuperSampleX/Y, Flags, BackBufferScale, AutoDepth, DisplayFlags,
     VBlankCount, Field, GammaRamps, GammaPending, PixelShader_Definition,
     DSOUND stream vtables and effects image.
   - 122 symbols still 0 (most are networking and Xbox Live, likely never
     called; Bink, DirectSound, some D3D, CRT math matter).
3. `D3D_SimpleRenderStateEncode` (jsfrecomp: `RS_ENCODE` 0x00282E80,
   indexed from state 0; check what the runtime expects).
4. Then: signatures for 4361 (`xbe_symbols --sign`) so `build.bat` makes the
   config itself; widescreen, as jsfrecomp does.
