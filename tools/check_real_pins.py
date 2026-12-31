#!/usr/bin/env python3
"""Every checkout of REAL in .github/workflows names CMake's SCILEX_REAL_TAG.

usage: tools/check_real_pins.py [--self-test]

A `repository: RECHE23/real-regex` step needs a `ref:` in the same `with:` block, and a reusable workflow's
`deps` JSON its "ref"; both must be the tag CMakeLists.txt fetches. A checkout without one builds against REAL's
default branch, whatever SciLex requires. Exits 1 on a drift, with each place.
"""
from __future__ import annotations

import json
import pathlib
import re
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
REAL_REPO = "RECHE23/real-regex"
UNREAD_REAL_RE = re.compile(
    r"reche23/real-regex"
    r"|github\.com/[^\s'\"]*/real-regex\b"
    r"|(?:git\s+clone|gh\s+repo\s+clone)\b.*\breal-regex\b"
    r"|(?:repository|'repository'|\"repository\"|'repo'|\"repo\")\s*:.*\breal-regex\b",
    re.I,
)
BLOCK_SCALAR_RE = re.compile(
    r"^(\s*)(?:(?:-\s+)*(?:[^:#\n]+?)\s*:\s*|-\s+)"
    r"(?:(?:![^\s]*|&[^\s]+)\s+)*[|>](?:[1-9][+-]?|[+-][1-9]?)?\s*$"
)


def is_real_repo(value: object) -> bool:
    """Return whether `value` names RECHE23/real-regex (GitHub repository names ignore case)."""
    return isinstance(value, str) and value.lower() == REAL_REPO.lower()


def can_open_quote(line: str, index: int, flow_depth: int) -> bool:
    """Return whether a YAML quoted scalar or key may start at `line[index]`."""
    prefix = line[:index].rstrip(" \t")
    has_space = index > 0 and line[index - 1] in " \t"
    while has_space:
        prop = re.search(r"(?:^|(?<=[\s\[{,:]))(?:![^\s,\[\]{}]*|&[^\s,\[\]{}]+)$", prefix)
        if not prop:
            break
        prefix = prefix[: prop.start()].rstrip(" \t")
        has_space = prop.start() > 0 and line[prop.start() - 1] in " \t"
    if not prefix:
        return True
    if prefix.endswith(":") and (has_space or flow_depth > 0):
        return True
    if has_space and re.fullmatch(r"(?:-\s+)*-", prefix):
        return True
    if flow_depth > 0 and prefix.endswith(("[", "{", ",")):
        return True
    return False


def strip_yaml_comment(line: str) -> str:
    """Drop an unquoted YAML `#` comment (at column 0 or preceded by whitespace)."""
    in_single = False
    in_double = False
    flow_depth = 0
    i = 0
    while i < len(line):
        ch = line[i]
        if in_single:
            if ch == "'":
                if i + 1 < len(line) and line[i + 1] == "'":
                    i += 2
                    continue
                in_single = False
        elif in_double:
            if ch == "\\" and i + 1 < len(line):
                i += 2
                continue
            if ch == '"':
                in_double = False
        else:
            if ch in "[{":
                flow_depth += 1
            elif ch in "]}":
                flow_depth = max(0, flow_depth - 1)
            elif ch == "'" and can_open_quote(line, i, flow_depth):
                in_single = True
            elif ch == '"' and can_open_quote(line, i, flow_depth):
                in_double = True
            elif ch == "#" and (i == 0 or line[i - 1] in " \t"):
                return line[:i]
        i += 1
    return line


def unquote_yaml_scalar(raw: str) -> str:
    """Read a single-line YAML scalar (single-quoted, double-quoted, or plain), dropping any trailing comment."""
    text = raw.strip()
    if not text or text.startswith("#"):
        return ""
    if text.startswith("'"):
        chars: list[str] = []
        i = 1
        while i < len(text):
            if text[i] == "'":
                if i + 1 < len(text) and text[i + 1] == "'":
                    chars.append("'")
                    i += 2
                    continue
                rest = text[i + 1 :].lstrip()
                if not rest or rest.startswith("#"):
                    return "".join(chars)
                break
            chars.append(text[i])
            i += 1
        raise ValueError(f"unterminated single-quoted scalar: {raw!r}")
    if text.startswith('"'):
        value, end = json.JSONDecoder().raw_decode(text)
        rest = text[end:].lstrip()
        if isinstance(value, str) and (not rest or rest.startswith("#")):
            return value
        raise ValueError(f"invalid double-quoted scalar: {raw!r}")
    return re.split(r"\s+#", text, maxsplit=1)[0].strip()


def parse_deps(raw: str) -> list[object]:
    """Parse a workflow's `deps:` value (a quoted JSON string or an inline JSON array)."""
    text = raw.strip()
    if text.startswith(("'", '"')):
        decoded = json.loads(unquote_yaml_scalar(text))
    else:
        decoded, end = json.JSONDecoder().raw_decode(text)
        rest = text[end:].lstrip()
        if rest and not rest.startswith("#"):
            raise ValueError(f"trailing text after deps JSON: {rest!r}")
    if not isinstance(decoded, list):
        raise ValueError("deps JSON must be a list")
    return decoded


def check_workflow(name: str, content: str, tag: str) -> tuple[int, list[str]]:
    """Return (REAL checkout sites, drift descriptions) for one workflow file."""
    bad: list[str] = []
    sites = 0
    lines = content.splitlines()
    block_indent: int | None = None
    for idx, line in enumerate(lines):
        number = idx + 1
        if block_indent is not None:
            if not line.strip():
                continue
            line_indent = len(line) - len(line.lstrip(" "))
            if line_indent > block_indent:
                if line.lstrip().startswith("#"):
                    continue
                if UNREAD_REAL_RE.search(line):
                    sites += 1
                    bad.append(f"{name}:{number}: unsupported REAL checkout form")
                continue
            block_indent = None
        code = strip_yaml_comment(line)
        if not code.strip():
            continue
        block_match = BLOCK_SCALAR_RE.match(code)
        if block_match:
            block_indent = len(block_match.group(1))
            continue
        handled_real = False
        deps_match = re.match(r"^\s*(?:deps|'deps'|\"deps\")\s*:\s*(.+?)\s*$", code)
        if deps_match and not re.match(r"^[|>](?:[1-9][+-]?|[+-][1-9]?)?$", deps_match.group(1).strip()):
            try:
                entries = parse_deps(deps_match.group(1))
            except (ValueError, json.JSONDecodeError):
                handled_real = True
                sites += 1
                bad.append(f"{name}:{number}: invalid deps JSON")
                continue
            for entry in entries:
                if not isinstance(entry, dict):
                    handled_real = True
                    sites += 1
                    bad.append(f"{name}:{number}: invalid deps entry")
                elif is_real_repo(entry.get("repo")):
                    handled_real = True
                    sites += 1
                    ref = entry.get("ref")
                    if not isinstance(ref, str) or not ref:
                        bad.append(f"{name}:{number}: deps entry has no ref (REAL's default branch)")
                    elif ref != tag:
                        bad.append(f"{name}:{number}: deps ref {ref}")
                elif UNREAD_REAL_RE.search(json.dumps(entry)):
                    handled_real = True
                    sites += 1
                    bad.append(f"{name}:{number}: unsupported REAL deps entry")
        repo_match = re.match(r"^(\s*)(?:repository|'repository'|\"repository\")\s*:\s*(.+?)\s*$", code)
        if repo_match:
            try:
                repo = unquote_yaml_scalar(repo_match.group(2))
            except ValueError:
                repo = ""
            if is_real_repo(repo):
                handled_real = True
                sites += 1
                indent = len(repo_match.group(1))
                start = idx
                while start > 0:
                    prev = lines[start - 1]
                    stripped = prev.lstrip()
                    if stripped and not stripped.startswith("#"):
                        prev_indent = len(prev) - len(stripped)
                        if prev_indent < indent or (prev_indent == indent and stripped.startswith("- ")):
                            break
                    start -= 1
                end = idx + 1
                while end < len(lines):
                    following = lines[end]
                    stripped = following.lstrip()
                    if stripped and not stripped.startswith("#"):
                        next_indent = len(following) - len(stripped)
                        if next_indent < indent or (next_indent == indent and stripped.startswith("- ")):
                            break
                    end += 1
                refs: list[str] = []
                for sibling in lines[start:end]:
                    if len(sibling) - len(sibling.lstrip()) != indent:
                        continue
                    ref_match = re.match(r"^\s*(?:ref|'ref'|\"ref\")\s*:\s*(.*)$", strip_yaml_comment(sibling))
                    if ref_match:
                        try:
                            refs.append(unquote_yaml_scalar(ref_match.group(1)))
                        except ValueError:
                            refs.append("")
                if not refs or not refs[0]:
                    bad.append(f"{name}:{number}: no ref (REAL's default branch)")
                elif refs[0] != tag:
                    bad.append(f"{name}:{number}: ref {refs[0]}")
        if not handled_real and UNREAD_REAL_RE.search(code):
            sites += 1
            bad.append(f"{name}:{number}: unsupported REAL checkout form")
    return sites, bad


def self_test() -> int:
    tag = "v2026.12.0"
    good = (
        "jobs:\n"
        "  a:\n"
        "    with:\n"
        '      deps: \'[{"repo":"RECHE23/real-regex","path":"real-regex","ref":"v2026.12.0"}]\'\n'
        "  b:\n"
        "    with:\n"
        '      deps: \'[{"ref": "v2026.12.0", "path": "real-regex", "repo": "RECHE23/real-regex"}]\'\n'
        "  c:\n"
        "    steps:\n"
        "      - uses: actions/checkout@v6\n"
        "        with:\n"
        '          repository: "RECHE23/real-regex"\n'
        "          ref: 'v2026.12.0'\n"
        "      - uses: actions/checkout@v6\n"
        "        with:\n"
        "          ref: v2026.12.0\n"
        "          repository: 'RECHE23/real-regex'\n"
        "          path: real-regex # checkout of RECHE23/real-regex\n"
    )
    cases = (
        ("pinned deps in either key order and quoted repositories pass", good, 4, False),
        (
            "deps entry without ref is refused",
            '    with:\n      deps: \'[{"repo":"RECHE23/real-regex","path":"real-regex"}]\'\n',
            1,
            True,
        ),
        (
            "deps entry with ref before repo and wrong tag is refused",
            '    with:\n      deps: \'[{"ref": "v2026.10.0", "repo": "RECHE23/real-regex"}]\'\n',
            1,
            True,
        ),
        (
            "deps entry with empty ref is refused",
            '    with:\n      deps: \'[{"repo": "RECHE23/real-regex", "ref": ""}]\'\n',
            1,
            True,
        ),
        (
            "malformed deps JSON is refused",
            "    with:\n      deps: '[{not json}]'\n",
            1,
            True,
        ),
        (
            "double-quoted repository without ref is refused",
            '      - uses: actions/checkout@v6\n        with:\n          repository: "RECHE23/real-regex"\n',
            1,
            True,
        ),
        (
            "single-quoted repository with wrong ref is refused",
            "      - uses: actions/checkout@v6\n        with:\n          repository: 'RECHE23/real-regex'\n"
            "          ref: main\n",
            1,
            True,
        ),
        (
            "lowercase repository and deps names are seen when pinned",
            "jobs:\n  a:\n    with:\n"
            '      deps: \'[{"repo":"reche23/real-regex","path":"real-regex","ref":"v2026.12.0"}]\'\n'
            "  b:\n    steps:\n      - uses: actions/checkout@v6\n        with:\n"
            "          repository: reche23/real-regex\n          ref: v2026.12.0\n",
            2,
            False,
        ),
        (
            "lowercase repository without ref is refused",
            "      - uses: actions/checkout@v6\n        with:\n          repository: reche23/real-regex\n",
            1,
            True,
        ),
        (
            "lowercase deps entry without ref is refused",
            '    with:\n      deps: \'[{"repo":"reche23/real-regex","path":"real-regex"}]\'\n',
            1,
            True,
        ),
        (
            "flow-mapping with: {repository: ...} on one line is refused",
            "      - uses: actions/checkout@v6\n        with: {repository: RECHE23/real-regex}\n",
            1,
            True,
        ),
        (
            "flow-mapping with: {deps: ...} on one line is refused",
            '    with: {deps: \'[{"repo":"RECHE23/real-regex","path":"real-regex"}]\'}\n',
            1,
            True,
        ),
        (
            "deps: with its value on the next line is refused",
            "    with:\n      deps:\n"
            '        \'[{"repo":"RECHE23/real-regex","path":"real-regex"}]\'\n',
            1,
            True,
        ),
        (
            "repository : with a space before the colon and no ref is refused",
            "      - uses: actions/checkout@v6\n        with:\n          repository : RECHE23/real-regex\n",
            1,
            True,
        ),
        (
            "quoted repository key without ref is refused",
            '      - uses: actions/checkout@v6\n        with:\n          "repository": RECHE23/real-regex\n',
            1,
            True,
        ),
        (
            "quoted deps key without ref is refused",
            '    with:\n      \'deps\': \'[{"repo":"RECHE23/real-regex","path":"real-regex"}]\'\n',
            1,
            True,
        ),
        (
            "git clone of REAL in a run: step is refused",
            "      - run: git clone https://github.com/RECHE23/real-regex\n",
            1,
            True,
        ),
        (
            "apostrophe in plain text does not swallow a trailing comment",
            "      - name: Don't float the pin  # RECHE23/real-regex\n",
            0,
            False,
        ),
        (
            "lone double quote in plain text does not swallow a trailing comment",
            '      - name: Say "hi  # RECHE23/real-regex\n',
            0,
            False,
        ),
        (
            "git clone after quoted # inside a run: | block is refused while # comment line is dropped",
            "      - run: |\n"
            "          # comment naming RECHE23/real-regex\n"
            '          echo "a # b" && git clone https://github.com/RECHE23/real-regex\n',
            1,
            True,
        ),
        (
            "git clone after quoted # inside a run: >-2 block is refused",
            "      - run: >-2\n"
            '          echo "a # b" && git clone https://github.com/RECHE23/real-regex\n',
            1,
            True,
        ),
        (
            "quoted value after a YAML tag keeps # inside quotes",
            '    with:\n      x: !t "a # RECHE23/real-regex"\n',
            1,
            True,
        ),
        (
            "quoted value after a YAML anchor keeps # inside quotes",
            "    with:\n      x: &a 'a # RECHE23/real-regex'\n",
            1,
            True,
        ),
    )
    failures = 0
    for label, workflow, expected_sites, should_fail in cases:
        sites, bad = check_workflow("ci.yml", workflow, tag)
        if sites != expected_sites or bool(bad) != should_fail:
            print(f"check_real_pins --self-test: FAILED — {label} (sites={sites}, bad={bad})")
            failures += 1
    with tempfile.TemporaryDirectory() as tmp:
        wf_dir = pathlib.Path(tmp)
        (wf_dir / "x.yaml").write_text(
            "jobs:\n  a:\n    steps:\n      - uses: actions/checkout@v6\n"
            "        with:\n          repository: RECHE23/real-regex\n"
        )
        sites, bad = check_workflows_dir(wf_dir, tag)
        if sites != 1 or not bad:
            print(f"check_real_pins --self-test: FAILED — .yaml workflow is read (sites={sites}, bad={bad})")
            failures += 1
    if failures:
        return 1
    print(f"check_real_pins --self-test: OK — {len(cases) + 1} cases")
    return 0


def check_workflows_dir(workflows_dir: pathlib.Path, tag: str) -> tuple[int, list[str]]:
    """Scan every .yml and .yaml workflow in `workflows_dir` for REAL pins."""
    bad: list[str] = []
    sites = 0
    paths = sorted(p for p in workflows_dir.iterdir() if p.is_file() and p.suffix in (".yml", ".yaml"))
    for path in paths:
        file_sites, file_bad = check_workflow(path.name, path.read_text(), tag)
        sites += file_sites
        bad.extend(file_bad)
    return sites, bad


def main() -> int:
    if sys.argv[1:] == ["--self-test"]:
        return self_test()
    found = re.search(r'^set\(SCILEX_REAL_TAG "(v[0-9][0-9.]*)"', (ROOT / "CMakeLists.txt").read_text(), re.M)
    if found is None:
        print("check_real_pins: no SCILEX_REAL_TAG in CMakeLists.txt")
        return 1
    tag = found.group(1)
    sites, bad = check_workflows_dir(ROOT / ".github" / "workflows", tag)
    if sites == 0:
        print("check_real_pins: no REAL checkout found in .github/workflows")
        return 1
    for place in bad:
        print(f"check_real_pins: {place}, not {tag}")
    if not bad:
        print(f"check_real_pins: REAL pinned at {tag} across {sites} site(s)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
