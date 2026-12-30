#!/usr/bin/env python3
"""Every checkout of REAL in .github/workflows names CMake's SCILEX_REAL_TAG.

usage: tools/check_real_pins.py

A `repository: RECHE23/real-regex` step needs a `ref:` in the same `with:` block, and a reusable workflow's
`deps` JSON its "ref"; both must be the tag CMakeLists.txt fetches. A checkout without one builds against REAL's
default branch, whatever SciLex requires. Exits 1 on a drift, with each place.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent


def main():
    found = re.search(r'^set\(SCILEX_REAL_TAG "(v[0-9][0-9.]*)"', (ROOT / "CMakeLists.txt").read_text(), re.M)
    if found is None:
        print("check_real_pins: no SCILEX_REAL_TAG in CMakeLists.txt")
        return 1
    tag, bad, sites = found.group(1), [], 0
    for path in sorted((ROOT / ".github" / "workflows").glob("*.yml")):
        lines = path.read_text().splitlines()
        for number, line in enumerate(lines, 1):
            for ref in re.findall(r'"repo":"RECHE23/real-regex"[^}]*"ref":"([^"]*)"', line):
                sites += 1
                if ref != tag:
                    bad.append(f"{path.name}:{number}: deps ref {ref}")
            if re.match(r"\s*repository:\s*RECHE23/real-regex\s*$", line):
                sites += 1
                indent = len(line) - len(line.lstrip())
                block = []
                for following in lines[number:]:
                    if following.strip() and len(following) - len(following.lstrip()) < indent:
                        break
                    block.append(following)
                refs = [m.group(1) for m in (re.match(r"\s*ref:\s*(\S+)", b) for b in block) if m]
                if not refs:
                    bad.append(f"{path.name}:{number}: no ref (REAL's default branch)")
                elif refs[0] != tag:
                    bad.append(f"{path.name}:{number}: ref {refs[0]}")
    for place in bad:
        print(f"check_real_pins: {place}, not {tag}")
    if not bad:
        print(f"check_real_pins: REAL pinned at {tag} across {sites} site(s)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
