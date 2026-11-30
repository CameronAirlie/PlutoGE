"""Where a shader's SPIR-V comes from: instruction counts by source file, by line, and by function.

Usage: python tools/Report-ShaderSize.py engine/render/shaders/BasicLit.slang fragmentMain [--top 40] [-D NAME[=VALUE]]

Slang inlines every call, so a function's inclusive count is its body times the copies inlined into the entry point.
A large count with many copies is a function called from several places or from an unrolled loop: the cheapest place to
make the shader smaller (docs/dev/rendering-performance.md "Shader size"). Needs slangc on PATH.
"""

import argparse
import collections
import re
import subprocess
import sys
import tempfile
from pathlib import Path

STRING = re.compile(r'(%\w+) = OpString "(.*)"$')
SOURCE = re.compile(r'(%\w+) = OpExtInst %void %\w+ DebugSource (%\w+)')
FUNCTION = re.compile(r'(%\w+) = OpExtInst %void %\w+ DebugFunction (%\w+)')
INLINED_AT = re.compile(r'(%\w+) = OpExtInst %void %\w+ DebugInlinedAt %uint_\d+ (%\w+)(?: (%\w+))?')
SCOPE = re.compile(r'DebugScope (%\w+)(?: (%\w+))?')
LINE = re.compile(r'DebugLine (%\w+) %uint_(\d+)')


def disassemble(shader, entry, defines):
    with tempfile.TemporaryDirectory() as directory:
        output = Path(directory) / "shader.spvasm"
        command = ["slangc", str(shader), "-entry", entry, "-target", "spirv-asm", "-profile", "spirv_1_3",
                   "-matrix-layout-column-major", "-g2", "-o", str(output)]
        for define in defines:
            command += ["-D", define]
        result = subprocess.run(command, capture_output=True, text=True)
        if not output.exists():
            sys.exit(f"slangc failed:\n{result.stderr}")
        return output.read_text(encoding="utf-8", errors="replace").splitlines()


def analyse(lines):
    strings, sources, functions, inlined_at = {}, {}, {}, {}
    files, source_lines, inclusive = collections.Counter(), collections.Counter(), collections.Counter()
    copies = collections.defaultdict(set)
    chains = {}
    scope = location = None
    in_function = False
    total = 0

    def chain(key):
        if key not in chains:
            out, at = [key], key[1]
            while at:
                parent, parent_at = inlined_at[at]
                out.append((parent, parent_at))
                at = parent_at
            chains[key] = out
        return chains[key]

    for raw in lines:
        line = raw.strip()
        if match := STRING.match(line):
            strings[match[1]] = match[2]
        elif match := SOURCE.match(line):
            sources[match[1]] = re.split(r"[\\/]+", strings.get(match[2], match[2]))[-1]
        elif match := FUNCTION.match(line):
            functions[match[1]] = strings.get(match[2], match[2])
        elif match := INLINED_AT.match(line):
            inlined_at[match[1]] = (match[2], match[3])
        else:
            if " OpFunction " in line:
                in_function = True
            if not in_function or not line or line.startswith(";"):
                continue
            if match := SCOPE.search(line):
                scope = (match[1], match[2])
                continue
            if match := LINE.search(line):
                location = (sources.get(match[1], match[1]), int(match[2]))
                continue
            if "OpExtInst %void" in line and "Debug" in line:
                continue
            total += 1
            if location:
                files[location[0]] += 1
                source_lines[location] += 1
            if scope:
                seen = set()
                for function, at in chain(scope):
                    name = functions.get(function, function)
                    copies[name].add(at)
                    if name not in seen:
                        seen.add(name)
                        inclusive[name] += 1
    return total, files, source_lines, inclusive, copies


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("shader", type=Path)
    parser.add_argument("entry")
    parser.add_argument("--top", type=int, default=40)
    parser.add_argument("-D", dest="defines", action="append", default=[], help="preprocessor define")
    args = parser.parse_args()

    total, files, source_lines, inclusive, copies = analyse(disassemble(args.shader, args.entry, args.defines))
    print(f"{args.shader.name} {args.entry}: {total} instructions\n")
    print("By source file")
    for name, count in files.most_common(args.top):
        print(f"{count:8d} {100 * count / total:5.1f}%  {name}")
    print("\nBy function (inclusive; copies counts inlining records, so it can overstate calls)")
    for name, count in inclusive.most_common(args.top):
        print(f"{count:8d} {100 * count / total:5.1f}%  x{len(copies[name]):<4d} {name}")
    print("\nBy source line")
    for (name, number), count in source_lines.most_common(args.top):
        print(f"{count:8d}  {name}:{number}")


if __name__ == "__main__":
    main()
