# Jedi Starfighter XBE Recomp (experiment)

An experiment: Star Wars Jedi Starfighter (Xbox, NTSC-U, 2002) on
[Xbox XBE Recomp](https://github.com/TGP482/XboxXBERecomp) (MIT), to compare
with our xboxrecomp-based port. Windows only for now, as the toolkit is; see
`docs/STATE.md` for how far it gets and what porting it elsewhere would take.

> [!NOTE]
> No game files are included. Supply your own copy of the game.

## Building (Windows)

1. Install Visual Studio 2022 with **Desktop development with C++**,
   **C++ Clang tools for Windows** and **C++ CMake tools for Windows**
   (`build.bat` offers to add the last two), and Git.
2. Put the game's files in `assets\`: `default.xbe` with the game's folders
   beside it.
3. Run `build.bat`. The first build recompiles the game. The exe is
   `out\build\release\JediStarfighter.exe`.

## Layout

- `sdk/`: a copy of Xbox XBE Recomp (upstream commit in `docs/STATE.md`),
  with our changes for XDK 4361 and other systems listed there
- `config/game.toml`: the recompiler's input for this game (addresses of XDK
  functions and data in the XBE, no game code)
- `src/common/game_info.cpp`: the game's name, settings and hooks;
  `src/game/`: overrides of recompiled functions

## Credits

- [Xbox XBE Recomp](https://github.com/TGP482/XboxXBERecomp), the recompiler
  and runtime this is built on, MIT licensed (`sdk/LICENSE`).
- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp), [Zydis](https://github.com/zyantific/zydis),
  [toml++](https://github.com/marzer/tomlplusplus), [Dear ImGui](https://github.com/ocornut/imgui)
  and [SDL](https://github.com/libsdl-org/SDL), as the toolkit credits them.
