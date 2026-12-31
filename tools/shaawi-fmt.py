#!/usr/bin/env python3
"""Simple formatter for Shaawi (.shw / .shaawi) source files."""
import re
import sys
from pathlib import Path

OPEN_KW = {
    "اذا", "إذا", "if",
    "لكل", "for",
    "طالما", "بينما", "while",
    "دالة", "func", "fn", "function",
    "سجل", "struct",
    "جرب", "try",
}
MID_KW = {"والا", "وإلا", "else", "elif", "امسك", "أمسك", "catch"}
CLOSE_KW = {"نهاية", "end"}


def first_word(stripped: str) -> str:
    m = re.match(r"([^\s\(\):\[\]{}]+)", stripped)
    return m.group(1) if m else ""


def format_shaawi(text: str, indent_size: int = 4) -> str:
    out_lines = []
    indent = 0
    for raw in text.splitlines():
        s = raw.strip()
        if not s:
            out_lines.append("")
            continue
        if s.startswith("//") or s.startswith("#"):
            out_lines.append((" " * (indent * indent_size)) + s)
            continue

        fw = first_word(s)
        is_brace_close = s.startswith("}")
        is_brace_open = s.endswith("{")

        if fw in CLOSE_KW or is_brace_close:
            indent = max(0, indent - 1)
            out_lines.append((" " * (indent * indent_size)) + s)
            if is_brace_open:
                indent += 1
            continue

        if fw in MID_KW:
            cur = max(0, indent - 1)
            out_lines.append((" " * (cur * indent_size)) + s)
            continue

        out_lines.append((" " * (indent * indent_size)) + s)

        if is_brace_open:
            indent += 1
        elif fw in OPEN_KW and not (s.endswith("نهاية") or s.endswith("end")):
            indent += 1

    # Collapse 3+ consecutive blank lines down to 2
    cleaned = []
    blanks = 0
    for line in out_lines:
        if line == "":
            blanks += 1
            if blanks <= 2:
                cleaned.append(line)
        else:
            blanks = 0
            cleaned.append(line)
    return "\n".join(cleaned).rstrip("\n") + "\n"


def main() -> int:
    if len(sys.argv) < 2:
        print("Usage: shaawi-fmt.py [--write] <file.shw> [...]", file=sys.stderr)
        return 1
    write = False
    files = []
    for arg in sys.argv[1:]:
        if arg in ("-w", "--write"):
            write = True
        else:
            files.append(Path(arg))
    for p in files:
        src = p.read_text(encoding="utf-8")
        formatted = format_shaawi(src)
        if write:
            p.write_text(formatted, encoding="utf-8")
        else:
            sys.stdout.write(formatted)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
