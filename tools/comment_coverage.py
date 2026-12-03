#!/usr/bin/env python3
"""Report lexical comment-line coverage of core project-owned C/C++ sources.

This measures comment density, not documentation quality or semantic coverage.
Only include/ and src/ are counted, excluding the CLI driver layer.
It neither builds the project nor changes files.
"""

import argparse
import json
import os
from pathlib import Path
import re
import sys


SOURCE_DIRS = ("include", "src")
EXCLUDED_PATHS = {"include/reemotion/driver", "src/driver"}
EXTENSIONS = {".h", ".hpp", ".c", ".cpp", ".cc", ".cxx", ".inc"}
EXCLUDED_DIRS = {"generated", "_deps", "CMakeFiles", "Play-", "pcsx2"}
RAW_START = re.compile(r'(?:u8|u|U|L)?R"([^\s()\\]{0,16})\(')
NUMBER = re.compile(r"(?:[0-9]|\.[0-9])(?:[eEpP][+-]|[a-zA-Z0-9_.]|'[a-zA-Z0-9_])*")


def logical_source(source):
    """Remove C line splices while retaining each character's physical line."""
    characters, lines = [], []
    line, index = 1, 0
    while index < len(source):
        if source.startswith("\\\n", index):
            index += 2
            line += 1
            continue
        character = source[index]
        characters.append(character)
        lines.append(line)
        line += character == "\n"
        index += 1
    return "".join(characters), lines


def count_source(source):
    """Classify physical lines, ignoring comment markers inside literals."""
    physical_lines = source.split("\n")
    if physical_lines[-1] == "":
        physical_lines.pop()
    nonblank = {line for line, text in enumerate(physical_lines, 1)
                if text.strip()}
    text, line_map = logical_source(source)
    comments, code = set(), set()

    def mark(target, start, end):
        if end > start:
            target.update(range(line_map[start], line_map[end - 1] + 1))

    index = 0
    while index < len(text):
        if text[index].isspace():
            index += 1
            continue
        if text.startswith("//", index):
            end = text.find("\n", index)
            end = len(text) if end < 0 else end
            mark(comments, index, end)
        elif text.startswith("/*", index):
            end = text.find("*/", index + 2)
            end = len(text) if end < 0 else end + 2
            mark(comments, index, end)
        elif match := RAW_START.match(text, index):
            end_marker = ')' + match[1] + '"'
            end = text.find(end_marker, match.end())
            end = len(text) if end < 0 else end + len(end_marker)
            mark(code, index, end)
        elif text[index] in "\"'":
            quote = text[index]
            end = index + 1
            while end < len(text):
                if text[end] == "\\":
                    end = min(end + 2, len(text))
                elif text[end] == quote:
                    end += 1
                    break
                else:
                    end += 1
            mark(code, index, end)
        elif match := NUMBER.match(text, index):
            # Apostrophes in C++ numeric separators are not character literals.
            end = match.end()
            mark(code, index, end)
        elif text[index].isalpha() or text[index] == "_":
            end = index + 1
            while end < len(text) and (text[end].isalnum() or text[end] == "_"):
                end += 1
            mark(code, index, end)
        else:
            end = index + 1
            mark(code, index, end)
        index = end

    comments &= nonblank
    code &= nonblank
    # A line containing only a removed splice still belongs to the denominator.
    return {
        "files": 1,
        "total_lines": len(physical_lines),
        "blank_lines": len(physical_lines) - len(nonblank),
        "nonblank_lines": len(nonblank),
        "comment_lines": len(comments),
        "comment_only_lines": len(comments - code),
        "mixed_lines": len(comments & code),
        "code_only_lines": len(nonblank - comments),
    }


def source_files(root):
    def fail(error):
        raise error

    for directory in SOURCE_DIRS:
        source_root = root / directory
        if not source_root.exists():
            continue
        for current, directories, files in os.walk(source_root, onerror=fail):
            directories[:] = sorted(name for name in directories
                                    if not name.startswith((".", "build", "cmake-build"))
                                    and name not in EXCLUDED_DIRS
                                    and (Path(current) / name).relative_to(root).as_posix()
                                    not in EXCLUDED_PATHS)
            for name in sorted(files):
                path = Path(current) / name
                if path.suffix in EXTENSIONS and not path.is_symlink():
                    yield path


def coverage(stats):
    denominator = stats["nonblank_lines"]
    return round(100 * stats["comment_lines"] / denominator, 2) if denominator else 0.0


def report(root):
    files, directories, total = [], {}, {}
    for path in source_files(root):
        relative = path.relative_to(root)
        stats = count_source(path.read_text(encoding="utf-8"))
        files.append({"path": relative.as_posix(), **stats,
                      "coverage_percent": coverage(stats)})
        depth = 3 if relative.parts[0] == "include" else 2
        group = Path(*relative.parts[:min(depth, len(relative.parts) - 1)]).as_posix()
        aggregate = directories.setdefault(group, {})
        for key, value in stats.items():
            aggregate[key] = aggregate.get(key, 0) + value
            total[key] = total.get(key, 0) + value
    if not files:
        raise ValueError("No project-owned C/C++ sources found")
    return {
        "root": str(root),
        "metric": "comment_lines / nonblank_lines * 100",
        "scope": list(SOURCE_DIRS),
        "excluded_paths": sorted(EXCLUDED_PATHS),
        "total": {**total, "coverage_percent": coverage(total)},
        "directories": [{"path": name, **stats, "coverage_percent": coverage(stats)}
                        for name, stats in sorted(directories.items())],
        "files": sorted(files, key=lambda item: item["path"]),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1],
                        help="Product directory (default: script's parent project)")
    parser.add_argument("--format", choices=("text", "json"), default="text")
    parser.add_argument("--files", action="store_true", help="Show individual files in text output")
    args = parser.parse_args()
    try:
        result = report(args.root.resolve(strict=True))
    except (OSError, UnicodeError, ValueError) as error:
        print(f"Comment coverage failed: {error}", file=sys.stderr)
        return 1
    if args.format == "json":
        print(json.dumps(result, indent=2))
        return 0
    print("C/C++ comment coverage: comment-bearing nonblank lines / nonblank lines")
    print("Scope: include/ and src/; excludes tests, tools and CLI driver components.")
    print("Mixed code/comment lines count once; blank comment interiors are excluded.")
    print("Lexical density only; inactive preprocessor branches are included.")
    print(f"{'Path':<52} {'Files':>5} {'Nonblank':>9} {'Comments':>9} {'Coverage':>9}")
    for row in [{"path": "TOTAL", **result["total"]}, *result["directories"]]:
        print(f"{row['path']:<52} {row['files']:>5} {row['nonblank_lines']:>9} "
              f"{row['comment_lines']:>9} {row['coverage_percent']:>8.2f}%")
    if args.files:
        print("\nFiles (least comment coverage first):")
        for row in sorted(result["files"], key=lambda item: (item["coverage_percent"], item["path"])):
            print(f"{row['coverage_percent']:>6.2f}% "
                  f"{row['comment_lines']:>5}/{row['nonblank_lines']:<5} {row['path']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
