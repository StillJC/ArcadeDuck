#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 StillJC
# SPDX-License-Identifier: GPL-3.0-only

import argparse
import os
from pathlib import Path
import re
import subprocess


def main():
    parser = argparse.ArgumentParser(description="Configure ArcadeDuck release metadata.")
    parser.add_argument("platform", choices=("windows", "appimage", "flatpak"))
    parser.add_argument("channel", choices=("dev", "stable", "pr"))
    parser.add_argument("build", help="Shared CI build number (Dxxxx, Rxxxx or Pxxxx)")
    parser.add_argument("revision", help="Full Git commit hash to build")
    parser.add_argument("--github-env", type=Path)
    args = parser.parse_args()

    root = Path(__file__).resolve().parent.parent
    revision = subprocess.check_output(["git", "rev-parse", "--verify", "HEAD"], cwd=root, text=True).strip()
    if revision != args.revision:
        parser.error(f"Expected revision {args.revision}, found {revision}")

    dev = args.channel == "dev"
    pr = args.channel == "pr"
    prefix = "P" if pr else "D" if dev else "R"
    if not re.fullmatch(prefix + r"[0-9]{4,}", args.build):
        parser.error(f"Expected a {prefix}xxxx build number")

    version_path = root / "src/scmversion/arcadeduck_version.h"
    source = version_path.read_bytes()
    matches = list(re.finditer(rb'^#define ARCADEDUCK_SEMANTIC_VERSION "([0-9]+\.[0-9]+\.[0-9]+(?:-dev)?)"\r?$', source, re.M))
    if len(matches) != 1:
        parser.error("Could not determine ArcadeDuck semantic version")
    match = matches[0]
    version = match[1].decode("ascii")
    if dev and not version.endswith("-dev"):
        parser.error("Development version must end in -dev")
    if args.channel == "stable" and version.endswith("-dev"):
        version = version[:-4]

    tag = "pr" if pr else "dev" if dev else "latest"
    title = f"ArcadeDuck v{version} - {'PR' if pr else 'Dev' if dev else 'Release'} {args.build}"
    env = {
        "ARCADEDUCK_CI_BUILD": args.build,
        "ARCADEDUCK_CI_CLEAN": "1",
        "ARCADEDUCK_RELEASE_VERSION": version,
        "ARCADEDUCK_RELEASE_TITLE": title,
        "ARCADEDUCK_RELEASE_TAG": tag,
        "ARCADEDUCK_RELEASE_SHA": revision,
    }

    tag_path = root / "src/scmversion/tag.h"
    if args.platform == "flatpak":
        if tag_path.exists():
            parser.error("Flatpak source contains tag.h; use a separate release checkout")
        flatpak_dir = root / "scripts/flatpak"
        manifest = flatpak_dir / "io.github.StillJC.ArcadeDuck.yaml"
        text = manifest.read_text(encoding="utf-8")
        anchor = "    build-options:\n"
        if text.count(anchor) != 1:
            parser.error("Could not locate ArcadeDuck Flatpak build-options")
        text = text.replace(anchor, anchor +
                            '      env:\n'
                            f'        ARCADEDUCK_CI_BUILD: "{args.build}"\n'
                            '        ARCADEDUCK_CI_CLEAN: "1"\n')
    elif pr:
        header = "#pragma once\n"
        if tag_path.exists() and tag_path.read_text(encoding="ascii") != header:
            parser.error("Existing tag.h does not match PR build; use a separate checkout")
    else:
        asset = ("arcadeduck-windows-x64-release.zip" if args.platform == "windows"
                 else "arcadeduck-linux-x64-release.AppImage")
        header = ("#pragma once\n"
                  f'#define SCM_RELEASE_ASSET "{asset}"\n'
                  '#define SCM_RELEASE_TAGS {"latest", "dev"}\n'
                  f'#define SCM_RELEASE_TAG "{tag}"\n')
        if tag_path.exists() and tag_path.read_text(encoding="ascii") != header:
            parser.error("Existing tag.h does not match requested release; use a separate checkout")

    if version.encode("ascii") != match[1]:
        version_path.write_bytes(source[:match.start(1)] + version.encode("ascii") + source[match.end(1):])

    if args.platform == "flatpak":
        generated = flatpak_dir / "arcadeduck-release.yaml"
        generated.write_text(text, encoding="utf-8")
        subprocess.run(["bash", str(root / "scripts/generate-metainfo.sh"), str(flatpak_dir)],
                       cwd=root, env={**os.environ, **env}, check=True)
        print(f"Manifest: {generated}")
    elif not pr or args.platform == "windows":
        tag_path.write_text(header, encoding="ascii")

    if args.github_env:
        with args.github_env.open("a", encoding="utf-8", newline="\n") as output:
            for key, value in env.items():
                output.write(f"{key}={value}\n")
    for key, value in env.items():
        print(f"{key}={value}")


if __name__ == "__main__":
    main()
