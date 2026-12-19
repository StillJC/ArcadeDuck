# Linux Release Packaging

This covers building the AppImage and Flatpak release packages. For an
ordinary development build, follow the [Linux build guide](BUILDING_LINUX.md).

The release packaging scripts target x86_64 Linux with Ubuntu 24.04 LTS as the
build environment. Qt 6.10 and newer need the Qt GuiPrivate CMake package for
the display widget; a successful build with Qt 6.7.2 does not establish
compatibility with newer Qt releases.

## Build environment

AppImage packaging uses the packages from the build guide plus:

```sh
sudo apt install patchelf wget rsync libfuse2t64 squashfs-tools desktop-file-utils
```

Flatpak packaging needs the following tools and user SDK:

```sh
sudo apt install flatpak flatpak-builder bubblewrap
flatpak remote-add --user --if-not-exists flathub \
    https://flathub.org/repo/flathub.flatpakrepo
flatpak install --user -y flathub \
    org.kde.Platform//6.11 org.kde.Sdk//6.11 \
    org.freedesktop.Sdk.Extension.llvm21//25.08
```

Flatpak builds its dependencies inside the SDK; it does not use the AppImage
host dependency prefix. The current manifest selects KDE 6.11 and LLVM 21.

## Dependency prefix

The AppImage is built against a prefix produced by
`scripts/deps/build-dependencies-linux.sh`, run from a work directory outside
the source checkout:

```sh
ROOT="$HOME/ArcadeDuck/source"
DEPS="$HOME/ArcadeDuck/dependencies"
mkdir -p "$HOME/ArcadeDuck/deps-work"
cd "$HOME/ArcadeDuck/deps-work"
bash "$ROOT/scripts/deps/build-dependencies-linux.sh" "$DEPS"
```

The script works in `deps-build` under the current directory. Use
`-download-only` to populate the verified source cache without compiling,
`-skip-download` to build from an already populated cache, and `-skip-cleanup`
to retain the build sources and cache. Do not bypass source checksum failures.

The prefix must not be shared with a simultaneous packaging run; packaging
temporarily moves and restores it. If a `.bak` directory remains following an
interrupted build, inspect it before attempting recovery.

## Distribution builds

Distributions can build against their own packages instead of the forks used
by the dependency script:

| Option | Default | Effect |
| --- | --- | --- |
| `ENABLE_DISCORD_PRESENCE` | `ON` | Build Discord Rich Presence (needs the discord-rpc headers) |
| `USE_SYSTEM_LIBS` | `OFF` | Use the system fmt, xxhash and minizip instead of the copies in `dep/` |
| `USE_PLUTOSVG` | `OFF` | Render SVG font glyphs with plutosvg (built with FreeType support) instead of lunasvg |

A stock shaderc install also works: CMake detects that it lacks the fork's
extended API and builds without it.

The `[Folders]` section of the settings file accepts `NVRAM` and `Prints` to
move those folders out of the data directory.

Native lightguns, mice and trackballs require host evdev permissions. See
[Linux input permissions](../README.md#linux-input-permissions) for setup.
Flatpak device access does not override host device permissions.

## Release packages

Use separate source checkouts at the same full Git revision for AppImage and
Flatpak. Release configuration writes an ignored updater header for AppImage.
The source version in `src/scmversion/arcadeduck_version.h` must end in `-dev`
for development builds and must not include it for stable releases. Keep the
Windows resource versions in that header synchronized with the semantic version.
The Flatpak checkout must not contain `src/scmversion/tag.h`.

Stable releases display the semantic version (for example, `1.0.0`). Development
builds and release titles use the semantic version with `-dev` and the short
Git commit (for example, `1.0.1-dev+123456789`). CI run numbers are retained for
binary provenance, but are not part of the displayed version or release titles. Local
builds with tracked source changes append the short Git commit and `.dirty`.
The examples below use a synthetic run number. Official builds must
use the run number assigned to the release workflow and the exact same
revision for all platforms. The rolling `latest` and `dev` tags are unchanged
so existing updaters continue to work.

```sh
APP_SRC="$HOME/ArcadeDuck/release-appimage/source"
FLAT_SRC="$HOME/ArcadeDuck/release-flatpak/source"
REV=$(git -C "$APP_SRC" rev-parse HEAD)
test "$(git -C "$FLAT_SRC" rev-parse HEAD)" = "$REV"

ARCADEDUCK_BUILD_JOBS=6 bash "$APP_SRC/scripts/build-linux-release.sh" \
    appimage stable 42 "$REV" \
    "$HOME/ArcadeDuck/release-appimage/build" "$DEPS"

bash "$FLAT_SRC/scripts/build-linux-release.sh" \
    flatpak stable 42 "$REV" \
    "$HOME/ArcadeDuck/release-flatpak/build"
```

For development packages, replace `stable 42` with `dev 42` and use
fresh checkouts whose source version ends in `-dev`. Both wrappers check the
embedded version and AppStream release identifier before completing the package.
The AppImage wrapper uses `APPIMAGE_EXTRACT_AND_RUN=1` for its packaging tools,
so it does not require a FUSE mount for those tools.

Each build directory contains a `packages` directory with the corresponding
package and `.sha256` file:

- `arcadeduck-linux-x64-release.AppImage`
- `arcadeduck-linux-x64-release.flatpak`

From each `packages` directory, verify with `sha256sum -c *.sha256`.

AppImage uses the GitHub release updater when launched as an AppImage. Flatpak
has no built-in updater; updates require a new bundle or a configured Flatpak
repository. A checksum confirms package integrity, not runtime compatibility.

Under WSL2, keep the checkouts, dependency prefix and build caches in the Linux
home directory and copy completed packages back to Windows after verifying
checksums. Flatpak packaging also requires a working bubblewrap sandbox.

## Validation

- Keep the same Flatpak work directory when retrying a failed module to reuse
  the completed dependency cache. Do not delete a working package to retry a build.
- Check `flatpak-build-release/metadata` for the selected runtime and inspect
  the executable in `flatpak-build-release/files/bin/arcadeduck-qt`.
- A build on Ubuntu 24.04 is not evidence that the AppImage will run on older
  distributions with an older glibc. Test the intended minimum host separately.
- Before publishing, test application startup, ROM access, controller input,
  graphics and audio on native Linux. WSL compilation does not establish native
  Linux runtime compatibility. Test updater installation separately.

The build scripts do not publish releases or include ROMs, BIOS files or CHDs.

## GitHub Actions

Development and stable workflows build Windows x64, AppImage and Flatpak from
one revision and build number. Release publication requires all three builds
and the Windows symbols archive. Pull requests use a separate `Pxxxx` build
number, preserve the source version and do not enable release updaters.
Manual workflow dispatch builds artifacts by default. Publication requires
selecting the publish option on the matching release branch.
