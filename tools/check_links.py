#!/usr/bin/env python3
"""Check repository Markdown file links and GitHub-style heading fragments.

Run from any directory. Ignored build/data trees are never scanned. External
URLs are counted but not fetched; this is a deterministic offline check.
"""

import argparse
import html
from pathlib import Path
import re
import subprocess
from urllib.parse import unquote, urlsplit


def without_fences(text):
    result = []
    fence = None
    for line in text.splitlines():
        marker = re.match(r"^\s*(`{3,}|~{3,})", line)
        if marker:
            run = marker[1]
            if fence is None:
                fence = run
            elif run[0] == fence[0] and len(run) >= len(fence):
                fence = None
            result.append("")
        else:
            result.append(line if fence is None else "")
    return "\n".join(result)


def anchors(text):
    result = set()
    counts = {}
    lines = without_fences(text).splitlines()
    for index, line in enumerate(lines):
        heading = re.match(r"^\s{0,3}#{1,6}\s+(.+?)(?:\s+#+\s*)?$", line)
        setext = index + 1 < len(lines) and re.fullmatch(r"\s{0,3}(?:=+|-+)\s*", lines[index + 1])
        if not heading and not (setext and line.strip()):
            continue
        title = heading[1] if heading else line.strip()
        title = re.sub(r"\[([^]]+)\]\([^)]*\)", r"\1", title)
        title = html.unescape(re.sub(r"<[^>]*>", "", title))
        slug = re.sub(r"[^\w\- ]", "", title.lower()).replace(" ", "-")
        number = counts.get(slug, 0)
        counts[slug] = number + 1
        candidate = f"{slug}-{number}" if number else slug
        while candidate in result:
            number += 1
            candidate = f"{slug}-{number}"
        counts[slug] = number + 1
        result.add(candidate)
    result.update(re.findall(r'<(?:a|h[1-6])\b[^>]*\b(?:id|name)=["\']([^"\']+)["\']', text, re.I))
    return result


def links(text):
    text = without_fences(text)
    text = re.sub(r"(`+)([^`]|(?!\1)`)*?\1", lambda m: " " * len(m[0]), text)
    definitions = {}
    for match in re.finditer(r"^\s{0,3}\[([^]\n]+)\]:\s*(<[^>]+>|\S+)", text, re.M):
        definitions[" ".join(match[1].lower().split())] = match[2].strip("<>")
    text = re.sub(r"^\s{0,3}\[[^]\n]+\]:[^\n]*", "", text, flags=re.M)
    # Balanced parentheses in destinations cover paths such as file(1).md.
    for match in re.finditer(r"\[([^]\n]*)\](\(|\[([^]\n]*)\])?", text):
        suffix = match[2]
        target = None
        if suffix == "(":
            pos = match.end()
            while pos < len(text) and text[pos].isspace():
                pos += 1
            start = pos
            if pos < len(text) and text[pos] == "<":
                end = text.find(">", pos + 1)
                if end >= 0:
                    target = text[pos + 1:end]
            else:
                depth = 0
                while pos < len(text):
                    char = text[pos]
                    if char == "\\" and pos + 1 < len(text):
                        pos += 2
                        continue
                    if depth == 0 and (char == ")" or char.isspace()):
                        break
                    if char == "(":
                        depth += 1
                    elif char == ")":
                        depth -= 1
                    pos += 1
                if pos < len(text):
                    target = text[start:pos]
        else:
            label = match[3] or match[1]
            target = definitions.get(" ".join(label.lower().split()))
        if target is not None:
            yield text.count("\n", 0, match.start()) + 1, target
    for match in re.finditer(r"<(https?://[^>\n]+|mailto:[^>\n]+)>", text):
        yield text.count("\n", 0, match.start()) + 1, match[1]


def check(root, files):
    errors = []
    local = external = 0
    cache = {}
    for source in files:
        for line, target in links(source.read_text()):
            target = html.unescape(re.sub(r"\\([\\`*{}\[\]()#+.!_<> -])", r"\1", target))
            url = urlsplit(target)
            if url.scheme or url.netloc:
                external += 1
                continue
            local += 1
            path = root / unquote(url.path).lstrip("/") if url.path.startswith("/") else source.parent / unquote(url.path)
            if not url.path:
                path = source
            if not path.exists():
                errors.append(f"{source.relative_to(root)}:{line}: missing path: {target}")
            elif url.fragment and path.suffix.lower() == ".md":
                if path not in cache:
                    cache[path] = anchors(path.read_text())
                if unquote(url.fragment) not in cache[path]:
                    errors.append(f"{source.relative_to(root)}:{line}: missing fragment: {target}")
    return errors, local, external


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="*", type=Path, help="Markdown files to check (default: all non-ignored repository Markdown)")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    if args.files:
        files = [path.resolve() for path in args.files]
    else:
        output = subprocess.check_output(["git", "ls-files", "-co", "--exclude-standard", "-z"], cwd=root)
        files = sorted({root / name for name in output.decode().split("\0") if name.lower().endswith(".md") and (root / name).is_file()})
    errors, local, external = check(root, files)
    for error in errors:
        print(error)
    print(f"Checked {len(files)} Markdown files: {local} local links, {len(errors)} errors; {external} external URLs not fetched.")
    return bool(errors)


if __name__ == "__main__":
    raise SystemExit(main())
