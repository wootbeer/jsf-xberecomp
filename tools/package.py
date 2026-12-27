"""Zips the built program for players, without anything of the game.

    python tools/package.py             after build.bat
    python tools/package.py --from DIR  of another build folder than out/build/release

Writes out/dist/JediStarfighter-<commit>-windows-x64.zip. JediStarfighter.dll, the game's code, stays out: the program
builds it from the player's own copy at its first start. Only the files listed below go in, and what was built here is
searched for bytes of the game's program and for this PC's user first.
"""
import getpass
import os
import subprocess
import sys
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
XBE = REPO / "assets" / "default.xbe"
NAME = "JediStarfighter"

# from the build's folder; a pattern has to find something
BUILT = [f"{NAME}.exe", "dxcompiler.dll", "dxil.dll", "compiler/clang.exe", "compiler/lld-link.exe",
         "compiler/xbe_recomp.exe", "compiler/LLVM-LICENSE.txt", f"compiler/{NAME}.lib", "compiler/config/*.toml",
         "compiler/config/missed.txt", "compiler/include/cpu/*", "compiler/include/freestanding/*",
         "compiler/xdk/*/layout.toml"]
MAY_LACK = ["compiler/config/missed.txt"]  # code the recompiler missed, once the game has reached any
# as others built them, and large
OTHERS = ["dxcompiler.dll", "dxil.dll", "compiler/clang.exe", "compiler/lld-link.exe"]
TEXTS = {"README.txt": "PLAYERS.md", "licenses/XboxXBERecomp.txt": "sdk/LICENSE",
         "licenses/THIRD_PARTY.txt": "sdk/THIRD_PARTY.txt", "licenses/SMAA.txt": "third_party/smaa/LICENSE.txt"}


def stop(why):
    sys.exit(f"error: {why}; nothing packaged")


def git(*args):
    try:
        return subprocess.run(("git", *args), cwd=REPO, capture_output=True, text=True).stdout.strip()
    except OSError:
        return ""


def newest(folder, pattern):
    """The match of the highest version."""
    def version(p):
        return [int(n) for part in p.parts for n in part.split(".") if n.isdigit()]
    return max(folder.glob(pattern), key=version, default=None) if folder.is_dir() else None


def windows_files():
    """Microsoft's runtime files, which a fresh Windows lacks: beside the program, and beside the recompiler."""
    programs = Path(os.environ.get("ProgramFiles(x86)", ""))
    where = programs / "Microsoft Visual Studio/Installer/vswhere.exe"
    if not where.exists():
        stop("Visual Studio was not found")
    studio = subprocess.run([str(where), "-latest", "-products", "*", "-property", "installationPath"],
                            capture_output=True, text=True).stdout.strip()
    crt = newest(Path(studio) / "VC/Redist/MSVC", "1*/x64/Microsoft.VC*.CRT")
    shader = programs / "Windows Kits/10/Redist/D3D/x64/d3dcompiler_47.dll"
    if not crt or not shader.exists():
        stop("the Visual C++ runtime or the Windows SDK's d3dcompiler_47.dll was not found")
    names = ["msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"]
    files = {name: crt / name for name in names} | {f"compiler/{name}": crt / name for name in names}
    return files | {"d3dcompiler_47.dll": shader}


def game_samples():
    """Pieces of the game's program, one from each 4 KB, that chance would not put elsewhere."""
    data = XBE.read_bytes()
    pieces = (data[at:at + 32] for at in range(0x1000, len(data) - 32, 4096))
    return {p for p in pieces if len(set(p)) >= 16}


def private_texts():
    """The user's folder, address and names, as they could end up in a build's paths."""
    home, user = str(Path.home()), getpass.getuser()
    texts = {home, home.replace("\\", "/"), git("config", "user.email"), f"\\{user}\\", f"/{user}/"}
    name = git("config", "user.name")
    if f"/{name}/".lower() not in git("remote", "get-url", "origin").lower():  # the repository's owner is public
        texts.add(name)
    return [t.lower() for t in texts if len(t) >= 6 and t.lower() != "/root/"]


def check(name, data, samples, private):
    if any(p in data for p in samples):
        stop(f"{name} has bytes of the game's program in it")
    low = data.lower()
    for text in private:
        if text.encode() in low or text.encode("utf-16-le") in low:
            stop(f"{name} has '{text}' in it (a build path?): build from a folder outside your user folder")


def main():
    args = sys.argv[1:]
    build = REPO / "out/build/release"
    if args[:1] == ["--from"] and len(args) == 2:
        build = Path(args[1])
    elif args:
        sys.exit(__doc__)
    if not (build / f"{NAME}.exe").exists():
        stop("no program; run build.bat first")
    if not XBE.exists():
        stop("assets/default.xbe is not there to compare with")
    commit = git("rev-parse", "--short=7", "HEAD") or "unknown"
    if git("status", "--porcelain", "--untracked-files=no"):
        commit += "-changed"
        print("note: there are changes not committed; the zip is named so")

    files = {}
    for pattern in BUILT:
        found = [p for p in sorted(build.glob(pattern)) if p.is_file()]
        if not found and pattern not in MAY_LACK:
            stop(f"{pattern} is missing from the build")
        files |= {p.relative_to(build).as_posix(): p for p in found}
    files |= {name: REPO / path for name, path in TEXTS.items()}
    samples, private = game_samples(), private_texts()
    if len(samples) < 200:
        stop("assets/default.xbe is not what it should be")
    for name, path in files.items():
        if name not in OTHERS:
            check(name, path.read_bytes(), samples, private)
    if os.name == "nt":
        files |= windows_files()

    folder = f"{NAME}-{commit}"
    out = REPO / "out/dist" / f"{folder}-windows-x64.zip"
    out.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for name, path in files.items():
            z.write(path, f"{folder}/{name}")
        z.writestr(f"{folder}/assets/PUT YOUR GAME HERE.txt",
                   "Your own copy of Star Wars Jedi Starfighter (Xbox, American): its disc image (.iso), or default.xbe "
                   "with the game's folders beside it.\r\n")
    print(f"wrote {out} ({out.stat().st_size / 1e6:.1f} MB, {len(files) + 1} files, checked for the game's bytes)")


if __name__ == "__main__":
    main()
