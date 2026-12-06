# Building ArcadeDuck on Windows

ArcadeDuck builds on Windows x64 with Visual Studio. To build Linux binaries
under WSL2, follow the [Linux build guide](BUILDING_LINUX.md) instead.

## Requirements

- Windows 10 or 11, x64
- [Git for Windows](https://git-scm.com/download/win)
- [Visual Studio 2026](https://visualstudio.microsoft.com/downloads/)
  (Community is sufficient) with the **Desktop development with C++**
  workload and its optional **C++ Clang tools for Windows** component

Visual Studio 2022 17.14 can also build the Clang configurations; the MSVC
configurations require Visual Studio 2026. Git must be on `PATH`; the build
uses it to generate version information.

## Source and dependencies

```powershell
git clone --branch dev https://github.com/StillJC/ArcadeDuck.git
cd ArcadeDuck
```

Qt, SDL2 and the other third-party libraries are not stored in the repository.
Download the prebuilt package from the
[dependencies release](https://github.com/StillJC/ArcadeDuck/releases/tag/dependencies),
check it and extract it into the repository root:

```powershell
$url = "https://github.com/StillJC/ArcadeDuck/releases/download/dependencies"
$deps = "ArcadeDuck-Windows-x64-Dependencies-2026-09-21.zip"
curl.exe -fLO "$url/$deps"
curl.exe -fLO "$url/SHA256SUMS.txt"
if (Select-String (Get-FileHash $deps).Hash SHA256SUMS.txt) { tar -xf $deps } else { Write-Error "Checksum mismatch" }
Remove-Item $deps, SHA256SUMS.txt
```

The package is extracted only if its checksum matches, creating
`dep\msvc\deps-x64`.

## Build

Open `ArcadeDuck.sln`, select the **ReleaseLTCG-Clang** configuration and the
**x64** platform, and run **Build > Build Solution**.

The executable and its runtime files are written to `bin\x64`:

```powershell
.\bin\x64\ArcadeDuck.exe
```

To launch from Visual Studio, set `arcadeduck-qt` as the startup project.
Settings and user data are stored beside the executable.
