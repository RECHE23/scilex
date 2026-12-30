#!/usr/bin/env python3
"""Configure, build and run a standalone CMake project from docs/site/getting-started.md's snippet.

usage: tools/check_cmake_snippet.py [--self-test] [--real-repo PATH_OR_URL]

Extracts the first ```cmake and ```cpp blocks of docs/site/getting-started.md, points
FetchContent_Declare(scilex ...) at this checkout's HEAD so the commit under test is exercised, and
configures, builds and runs the program in an isolated temporary directory with no sibling checkout of
REAL (so SCILEX_FETCH_DEPS fetches REAL, as documented).
"""
from __future__ import annotations

import argparse
import os
import pathlib
import re
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
GUIDE = ROOT / "docs" / "site" / "getting-started.md"
DECLARE = re.compile(
    r"^(FetchContent_Declare\(scilex\s+GIT_REPOSITORY\s+)https://github\.com/RECHE23/scilex(\s+GIT_TAG\s+)v[0-9]+\.[0-9]+\.[0-9]+(\))$",
    re.M,
)
EXPECTED_OUTPUT = "1 if\n2 x\n4 +\n3 42\n"


def fenced_block(markdown: str, language: str) -> str | None:
    match = re.search(rf"^```{re.escape(language)}\n(.*?)^```", markdown, re.M | re.S)
    return match.group(1) if match else None


def prepare_project(markdown: str, repo_posix: str, git_rev: str) -> tuple[str, str]:
    """Return (CMakeLists.txt, main.cpp) built from the guide's CMake and C++ blocks."""
    cmake_snippet = fenced_block(markdown, "cmake")
    if cmake_snippet is None:
        raise ValueError("no ```cmake block in getting-started.md")
    cpp_snippet = fenced_block(markdown, "cpp")
    if cpp_snippet is None:
        raise ValueError("no ```cpp block in getting-started.md")
    if DECLARE.search(cmake_snippet) is None:
        raise ValueError("```cmake block has no FetchContent_Declare(scilex ... GIT_TAG vX.Y.Z) line")
    rewritten = DECLARE.sub(rf'\g<1>"{repo_posix}"\g<2>{git_rev}\g<3>', cmake_snippet, count=1)
    cmake_lists = (
        "cmake_minimum_required(VERSION 3.16)\n"
        "project(scilex_getting_started LANGUAGES CXX)\n"
        "add_executable(app main.cpp)\n"
        + rewritten
    )
    return cmake_lists, cpp_snippet


def self_test() -> int:
    good = (
        "```cmake\n"
        "include(FetchContent)\n"
        "FetchContent_Declare(scilex GIT_REPOSITORY https://github.com/RECHE23/scilex GIT_TAG v2026.10.12)\n"
        "set(SCILEX_FETCH_DEPS ON)\n"
        "FetchContent_MakeAvailable(scilex)\n"
        "target_link_libraries(app PRIVATE scilex::scilex)\n"
        "```\n\n"
        "```cpp\n"
        "int main() { return 0; }\n"
        "```\n"
    )
    cases = (
        ("valid guide blocks prepare CMakeLists.txt and main.cpp", good, False),
        ("missing cmake block is refused", good.replace("```cmake", "```text"), True),
        ("missing cpp block is refused", good.replace("```cpp", "```text"), True),
        ("missing FetchContent_Declare tag is refused", good.replace(" GIT_TAG v2026.10.12", ""), True),
    )
    failures = 0
    for label, text, should_fail in cases:
        failed = False
        try:
            cmake_lists, main_cpp = prepare_project(text, "/repo/scilex", "deadbeef")
            if '"/repo/scilex" GIT_TAG deadbeef)' not in cmake_lists or "int main()" not in main_cpp:
                failed = True
        except ValueError:
            failed = True
        if failed != should_fail:
            print(f"check_cmake_snippet --self-test: FAILED — {label}")
            failures += 1
    if failures:
        return 1
    print(f"check_cmake_snippet --self-test: OK — {len(cases)} cases")
    return 0


def run_check(real_repo: str | None) -> int:
    rev = subprocess.check_output(["git", "-C", str(ROOT), "rev-parse", "HEAD"], text=True).strip()
    try:
        cmake_lists, main_cpp = prepare_project(GUIDE.read_text(encoding="utf-8"), ROOT.as_posix(), rev)
    except ValueError as exc:
        print(f"check_cmake_snippet: {exc}")
        return 1

    with tempfile.TemporaryDirectory(prefix="scilex-snippet-") as tmp:
        base = pathlib.Path(tmp)
        src = base / "project"
        build = base / "build"
        src.mkdir()
        (src / "CMakeLists.txt").write_text(cmake_lists, encoding="utf-8")
        (src / "main.cpp").write_text(main_cpp, encoding="utf-8")

        configure = ["cmake", "-S", str(src), "-B", str(build), "-DCMAKE_BUILD_TYPE=Release"]
        if real_repo:
            configure.append(f"-DSCILEX_REAL_REPO={real_repo}")
        subprocess.run(configure, check=True)
        subprocess.run(["cmake", "--build", str(build), "--config", "Release"], check=True)

        candidates = [build / "app", build / "Release" / "app", build / "app.exe", build / "Release" / "app.exe"]
        binary = next((p for p in candidates if p.is_file() and os.access(p, os.X_OK)), None)
        if binary is None:
            print("check_cmake_snippet: built executable 'app' not found")
            return 1
        completed = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
        if completed.stdout.replace("\r\n", "\n") != EXPECTED_OUTPUT:
            print(f"check_cmake_snippet: unexpected output:\n{completed.stdout!r}")
            return 1

    print("check_cmake_snippet: OK — documented CMake snippet configured, built and ran")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true", help="run extraction self-tests")
    parser.add_argument("--real-repo", help="override SCILEX_REAL_REPO (for offline checks)")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    return run_check(args.real_repo)


if __name__ == "__main__":
    sys.exit(main())
