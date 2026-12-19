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
    parser.add_argument("build", help="Shared CI run number (Pxxxx for pull requests)")
    parser.add_argument("revision", help="Full Git commit hash to build")
    parser.add_argument("--github-env", type=Path)
    args = parser.parse_args()

    root = Path(__file__).resolve().parent.parent
    revision = subprocess.check_output(["git", "rev-parse", "--verify", "HEAD"], cwd=root, text=True).strip()
    if revision != args.revision:
        parser.error(f"Expected revision {args.revision}, found {revision}")

    dev = args.channel == "dev"
    pr = args.channel == "pr"
    if not re.fullmatch(r"P[0-9]{4,}" if pr else r"[0-9]+", args.build):
        parser.error("Expected a Pxxxx build number" if pr else "Expected a numeric CI run number")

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
        parser.error("Stable version must not end in -dev")

    resource_version = version.removesuffix("-dev") + ".0"
    for name, expected in (("ARCADEDUCK_WINDOWS_RESOURCE_VERSION", resource_version.replace(".", ",")),
                           ("ARCADEDUCK_WINDOWS_RESOURCE_VERSION_DOTTED", f'"{resource_version}"')):
        pattern = rb"^#define " + name.encode("ascii") + rb" ([^\r\n]+)\r?$"
        values = re.findall(pattern, source, re.M)
        if values != [expected.encode("ascii")]:
            parser.error(f"{name} must match semantic version: {expected}")

    tag = "pr" if pr else "dev" if dev else "latest"
    title = f"ArcadeDuck v{version}"
    if dev:
        title += f"+{revision[:9]}"
    elif pr:
        title += f" - PR {args.build}"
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
