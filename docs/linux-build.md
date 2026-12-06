# Building ArcadeDuck on Linux

The release packaging scripts target x86_64 Linux. Ubuntu 24.04 LTS is the
initial build environment, including Ubuntu 24.04 under WSL2. Native builds
on other distributions may require different development packages.

Build from the combined Linux-compatible source tree. Qt 6.10 and newer need
the Qt GuiPrivate CMake package for the display widget. A successful build
with Qt 6.7.2 does not establish compatibility with newer Qt releases.

## Build environment

For Ubuntu 24.04, the following is a starting package set for building the
bundled dependencies and packaging the application. A clean-machine build
should be used to verify the complete package set before changing the CI image.

```sh
sudo apt update
sudo apt install build-essential clang lld cmake ninja-build git pkg-config \
    curl wget ca-certificates unzip xz-utils rsync autoconf automake libtool \
    patch patchelf python3 perl bison flex gperf nasm binutils \
    libgl1-mesa-dev libegl1-mesa-dev libvulkan-dev libdrm-dev \
    libudev-dev libevdev-dev libinput-dev libwayland-dev wayland-protocols \
    extra-cmake-modules libxkbcommon-dev libxkbcommon-x11-dev \
    libx11-dev libx11-xcb-dev libxcb1-dev libxcb-cursor-dev libxcb-glx0-dev \
    libxcb-icccm4-dev libxcb-image0-dev libxcb-keysyms1-dev libxcb-randr0-dev \
    libxcb-render-util0-dev libxcb-shape0-dev libxcb-shm0-dev libxcb-sync-dev \
    libxcb-util-dev libxcb-xfixes0-dev libxcb-xkb-dev libxcb-xinput-dev \
    libxcb-xinerama0-dev libxext-dev libxfixes-dev libxi-dev libxrender-dev \
    libxrandr-dev libgtk-3-dev libfontconfig1-dev libdbus-1-dev \
    libasound2-dev libpulse-dev libpipewire-0.3-dev libssl-dev \
    libcurl4-openssl-dev zlib1g-dev libavcodec-dev libavformat-dev \
    libavutil-dev libswresample-dev libswscale-dev libfuse2t64 \
    squashfs-tools desktop-file-utils
```

For Flatpak packaging, install the additional tools and user SDK:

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

## Native build with bundled dependencies

Use a source checkout on the Linux filesystem. Set the paths below to match
your checkout and choose a build directory outside it.

```sh
ROOT="$HOME/ArcadeDuck/source"
WORK="$HOME/ArcadeDuck/native-build"
DEPS="$HOME/ArcadeDuck/dependencies"
mkdir -p "$WORK"
cd "$WORK"
bash "$ROOT/scripts/deps/build-dependencies-linux.sh" "$DEPS"

cmake -S "$ROOT" -B "$WORK/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_PREFIX_PATH="$DEPS"
cmake --build "$WORK/build" --parallel 6
```

The executable is in `$WORK/build/bin/arcadeduck-qt`. The dependency script
uses `deps-build` under the current working directory. Use `-download-only`
to populate the verified source cache without compiling, and `-skip-download`
to build from an already populated cache. Use `-skip-cleanup` if the build
sources and cache need to be retained. Do not bypass source checksum failures.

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

## Lightguns and mice

Lightguns and mice are read per device through evdev, the Linux counterpart
of Windows Raw Input. The user needs read access to `/dev/input/event*`.

## Release packages

Use separate source checkouts at the same full Git revision for AppImage and
Flatpak. Release configuration writes an ignored updater header for AppImage
and strips the `-dev` suffix from the version header for stable builds. Do not
run release configuration against a development checkout you intend to keep
unmodified. The Flatpak checkout must not contain `src/scmversion/tag.h`.

Build numbers use `D` followed by at least four digits for development and `R`
followed by at least four digits for stable. The examples below use a synthetic
stable build number. Official builds must use the build number assigned to the
release workflow and the exact same revision for all platforms.

```sh
APP_SRC="$HOME/ArcadeDuck/release-appimage/source"
FLAT_SRC="$HOME/ArcadeDuck/release-flatpak/source"
REV=$(git -C "$APP_SRC" rev-parse HEAD)
test "$(git -C "$FLAT_SRC" rev-parse HEAD)" = "$REV"

ARCADEDUCK_BUILD_JOBS=6 bash "$APP_SRC/scripts/build-linux-release.sh" \
    appimage stable R0042 "$REV" \
    "$HOME/ArcadeDuck/release-appimage/build" "$DEPS"

bash "$FLAT_SRC/scripts/build-linux-release.sh" \
    flatpak stable R0042 "$REV" \
    "$HOME/ArcadeDuck/release-flatpak/build"
```

For development packages, replace `stable R0042` with `dev D0042` and use
fresh checkouts whose source version ends in `-dev`. Both wrappers check the
embedded version and AppStream release identifier before completing the package.
The AppImage wrapper uses `APPIMAGE_EXTRACT_AND_RUN=1` for its packaging tools,
so it does not require a FUSE mount for those tools.

Each build directory contains a `packages` directory with the corresponding
package and `.sha256` file:

- `arcadeduck-linux-x64-release.AppImage`
- `arcadeduck-linux-x64-release.flatpak`

From each `packages` directory, verify with `sha256sum -c *.sha256`.
The AppImage dependency prefix must not be shared with a simultaneous packaging
run; packaging temporarily moves and restores it. If a `.bak` directory remains
following an interrupted build, inspect it before attempting recovery.

AppImage uses the GitHub release updater when launched as an AppImage. Flatpak
has no built-in updater; updates require a new bundle or a configured Flatpak
repository. A checksum confirms package integrity, not runtime compatibility.

## WSL2

Use an x86_64 WSL2 distribution and keep the source, dependency prefix and build
caches under the Linux home directory, not under `/mnt/c` or another mounted
Windows drive. Copy completed packages and logs back to Windows after verifying
checksums. Flatpak packaging also requires a working bubblewrap sandbox.

The separate maintainer PowerShell wrapper can transfer a verified Windows
worktree to isolated WSL checkouts and invoke the same release scripts. Its
`-PrepareOnly` mode tests source transfer without compilation. Its
`-IncludeWorkingChanges` option is for local validation only: the displayed Git
revision does not identify uncommitted source changes. The wrapper is local
maintainer tooling, not a dependency of the repository's Linux build scripts.

## Validation and troubleshooting

- Capture the complete build output. For Ninja failures, inspect the first
  `FAILED:` block and the associated compiler error rather than the final
  `subcommand failed` message.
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
