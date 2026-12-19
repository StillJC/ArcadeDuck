# Building ArcadeDuck on Linux

Ubuntu 24.04 LTS on x86_64 is the reference environment. These steps have
been verified under WSL2; see [WSL2](#wsl2) for its setup. Windows builds are
covered in the [Windows build guide](BUILDING_WINDOWS.md), and AppImage and
Flatpak release packaging in [Linux release packaging](LINUX_PACKAGING.md).

## Packages

```sh
sudo apt update
sudo apt install build-essential clang lld cmake ninja-build git pkg-config \
    curl ca-certificates unzip xz-utils autoconf automake libtool \
    patch python3 perl bison flex gperf nasm binutils \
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
    libavutil-dev libswresample-dev libswscale-dev
```

## Source and dependencies

```sh
git clone --branch dev https://github.com/StillJC/ArcadeDuck.git
cd ArcadeDuck
scripts/deps/build-dependencies-linux.sh deps
```

The dependency script downloads and checksums Qt, SDL2 and the other
third-party libraries, builds them and installs them into `deps`. This is the
longest step of the build.

## Build

```sh
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_PREFIX_PATH="$PWD/deps"
cmake --build build
```

The executable and its resources are written to `build/bin`:

```sh
./build/bin/arcadeduck-qt
```

Settings and user data are stored in `~/.local/share/arcadeduck`, or in
`$XDG_CONFIG_HOME/arcadeduck` when that variable is set.

For native mouse, trackball and lightgun input, see
[Linux input permissions](../README.md#linux-input-permissions).

## WSL2

Install Ubuntu 24.04 from PowerShell, then run the steps above inside it:

```powershell
wsl --install -d Ubuntu-24.04
```

Clone into the Linux home directory, not a Windows drive under `/mnt`.
ArcadeDuck's window is displayed through WSLg, which is included with current
WSL releases.
