#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 StillJC
# SPDX-License-Identifier: GPL-3.0-only

set -euo pipefail

if [[ $# -lt 5 || $# -gt 6 ]]; then
    echo "Usage: $0 <appimage|flatpak> <dev|stable|pr> <build> <revision> <work directory> [dependency prefix]" >&2
    exit 1
fi

TARGET=$1
CHANNEL=$2
BUILD=$3
REVISION=$4
ROOT=$(realpath "$(dirname "${BASH_SOURCE[0]}")/..")
WORK=$(realpath -m "$5")
APPID=io.github.StillJC.ArcadeDuck
NAME=arcadeduck-linux-x64-release

if [[ $(uname -m) != x86_64 ]]; then
    echo "Linux release packaging requires x86_64." >&2
    exit 1
fi
if [[ "$WORK" == / || "$WORK" == "$ROOT" || "$WORK" == "$ROOT/"* ]]; then
    echo "Use a work directory outside the source checkout." >&2
    exit 1
fi

case "$TARGET" in
    appimage)
        if [[ $# -ne 6 ]]; then
            echo "AppImage requires a built dependency prefix." >&2
            exit 1
        fi
        DEPS=$(realpath -e "$6")
        if [[ ! -x "$DEPS/bin/qmake" || -e "$DEPS.bak" || -L "$DEPS.bak" ]]; then
            echo "Invalid dependency prefix or existing dependency backup: $DEPS" >&2
            exit 1
        fi
        JOBS=${ARCADEDUCK_BUILD_JOBS:-$(getconf _NPROCESSORS_ONLN)}
        if [[ ! "$JOBS" =~ ^[1-9][0-9]*$ ]]; then
            echo "Invalid ARCADEDUCK_BUILD_JOBS: $JOBS" >&2
            exit 1
        fi
        PACKAGE="$NAME.AppImage"
        ;;
    flatpak)
        if [[ $# -ne 5 ]]; then
            echo "Flatpak builds dependencies within its SDK." >&2
            exit 1
        fi
        PACKAGE="$NAME.flatpak"
        ;;
    *)
        echo "Unknown Linux package type: $TARGET" >&2
        exit 1
        ;;
esac

mkdir -p "$WORK/packages"
STAGE=$(mktemp -d "$WORK/.release.XXXXXX")
trap 'rm -rf -- "$STAGE"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

python3 "$ROOT/scripts/configure-release.py" "$TARGET" "$CHANNEL" "$BUILD" "$REVISION"
export ARCADEDUCK_CI_BUILD="$BUILD"
export ARCADEDUCK_CI_CLEAN=1
VERSION_ID=$(bash "$ROOT/src/scmversion/gen_scmversion.sh" --version-id)

check_version() {
    if ! strings -a "$1" | grep -Fx -- "ArcadeDuck v$VERSION_ID"; then
        echo "Version mismatch in $1: expected ArcadeDuck v$VERSION_ID" >&2
        return 1
    fi
    if ! strings -a "$1" | grep -Fx -- "$REVISION"; then
        echo "Revision mismatch in $1: expected $REVISION" >&2
        return 1
    fi
}

check_metainfo() {
    grep -F "<release version=\"$VERSION_ID\"" "$1"
}

cd "$WORK"
if [[ "$TARGET" == appimage ]]; then
    cmake -S "$ROOT" -B "$WORK/build-appimage" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=OFF \
        -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
        -DCMAKE_PREFIX_PATH="$DEPS"
    cmake --build "$WORK/build-appimage" --parallel "$JOBS"
    check_version "$WORK/build-appimage/bin/arcadeduck-qt"

    mkdir -p "$WORK/appimage-package"
    cd "$WORK/appimage-package"
    APPIMAGE_EXTRACT_AND_RUN=1 bash "$ROOT/scripts/appimage/make-appimage.sh" \
        "$ROOT" "$WORK/build-appimage" "$DEPS" "$STAGE/$NAME"
    check_version "$WORK/appimage-package/ArcadeDuck.AppDir/usr/bin/arcadeduck-qt"
    check_metainfo "$WORK/appimage-package/ArcadeDuck.AppDir/usr/share/metainfo/$APPID.metainfo.xml"
else
    flatpak-builder --user --force-clean --disable-rofiles-fuse \
        --repo=flatpak-repo-release flatpak-build-release \
        "$ROOT/scripts/flatpak/arcadeduck-release.yaml"
    check_version "$WORK/flatpak-build-release/files/bin/arcadeduck-qt"
    check_metainfo "$WORK/flatpak-build-release/files/share/metainfo/$APPID.metainfo.xml"
    flatpak build-bundle flatpak-repo-release "$STAGE/$PACKAGE" "$APPID" \
        --runtime-repo=https://flathub.org/repo/flathub.flatpakrepo
fi

cd "$STAGE"
test -s "$PACKAGE"
sha256sum "$PACKAGE" > "$PACKAGE.sha256"
mv -f -- "$PACKAGE" "$PACKAGE.sha256" "$WORK/packages/"
cd "$WORK/packages"
sha256sum -c "$PACKAGE.sha256"
echo "Package: $WORK/packages/$PACKAGE"
