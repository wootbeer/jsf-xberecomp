#!/usr/bin/env python3
"""The draws the game is known to make, into the list its shaders are built from at a player's first start.

    shader_list.py RECORDING...     adds what the recordings have to src/common/shader_list.inc
    shader_list.py --new RECORDING...   writes it anew, after a change to DrawRecipe (sdk/runtime/gpu/shader_list.h)

A recording is made by playing on Vulkan with XBE_SHADER_LIST=file in the environment and MSAA off. A line is settings
alone: which of the game's own shaders a draw uses is an offset, never the shader.
"""
import pathlib
import re
import sys

OUT = pathlib.Path(__file__).resolve().parent.parent / "src/common/shader_list.inc"
LINE = re.compile(r"(?:[0-9A-F]+:[0-9A-F]+ ?)+")


def key(line):
    return [tuple(int(x, 16) for x in pair.split(":")) for pair in line.split()]


def main():
    args = sys.argv[1:]
    new = "--new" in args
    paths = [a for a in args if a != "--new"]
    if not paths:
        sys.exit(__doc__)
    lines = set()
    if not new:
        lines |= set(re.findall(r'"([^"]*)"', OUT.read_text().partition("{")[2]))
    before = len(lines)
    for p in paths:
        for line in pathlib.Path(p).read_text().splitlines():
            line = line.strip()
            if LINE.fullmatch(line):  # a run stopped while writing one leaves half a line: it has no samples
                lines.add(line)
    text = "".join(f'    "{line}",\n' for line in sorted(lines, key=key))
    OUT.write_text("// written by tools/shader_list.py: DrawRecipe's words, sdk/runtime/gpu/shader_list.h\n"
                   f"constexpr std::array<const char*, {len(lines)}> kShaderLines = {{\n{text}}};\n")
    print(f"{len(lines)} draws, {len(lines) - before} of them new")


if __name__ == "__main__":
    main()
