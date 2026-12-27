<p align="center">
  <a href="https://stilljc.github.io/ArcadeDuck-Site/">
    <img src="./data/resources/images/duck.png" alt="ArcadeDuck" width="300">
  </a>
</p>

<h1 align="center">ArcadeDuck</h1>

<p align="center">
  An arcade-focused emulator for hardware derived from the original PlayStation architecture.
  <br>
  Built on the final GPL-era DuckStation codebase and focused on PS1-derived arcade hardware.
</p>

<p align="center">
  <a href="https://github.com/StillJC/ArcadeDuck/releases">
    <img alt="Stable Release" src="https://img.shields.io/github/v/release/StillJC/ArcadeDuck?style=for-the-badge&logo=github&label=Stable">
  </a>
  <a href="https://github.com/StillJC/ArcadeDuck/releases/tag/dev">
    <img alt="Development Release" src="https://img.shields.io/badge/Dev-Latest%20Build-2f81f7?style=for-the-badge&logo=github">
  </a>
  <a href="https://github.com/StillJC/ArcadeDuck/actions/workflows/release-main.yml">
    <img alt="Stable Build Status" src="https://img.shields.io/github/actions/workflow/status/StillJC/ArcadeDuck/release-main.yml?branch=main&style=for-the-badge&logo=githubactions&label=Stable%20Build">
  </a>
  <a href="https://github.com/StillJC/ArcadeDuck/actions/workflows/release-dev.yml">
    <img alt="Development Build Status" src="https://img.shields.io/github/actions/workflow/status/StillJC/ArcadeDuck/release-dev.yml?branch=dev&style=for-the-badge&logo=githubactions&label=Dev%20Build">
  </a>
  <a href="https://discord.gg/e3ADpmY54f">
    <img alt="Discord" src="https://img.shields.io/discord/1524596045097599099?style=for-the-badge&logo=discord&label=Discord">
  </a>
</p>

ArcadeDuck started as an attempt to improve *The Simpsons Bowling* on Windows. That was apparently not enough trouble, so it grew into a broader project for PlayStation-derived arcade hardware and all the extra machinery arcade manufacturers bolted onto it.

ArcadeDuck is not intended to replace DuckStation as a retail PlayStation emulator. It is focused on arcade systems built around related PlayStation hardware.

## Get Started

> Please refer to [our website](https://stilljc.github.io/ArcadeDuck-Site/) for setup, supported hardware, compatibility, and documentation.

### Linux input permissions

Native mouse, trackball and lightgun input uses evdev and requires read access to the corresponding `/dev/input/event*` devices. If a device is detected but its buttons or movement cannot be bound, check your input device permissions.

On distributions that grant this access through the `input` group, run the following as your normal user:

```sh
sudo usermod -aG input "$USER"
```

Log out completely and log back in (or reboot), then restart ArcadeDuck. This applies to AppImage, Flatpak and native builds. Flatpak also requires access to the devices inside its sandbox.

Membership in `input` can grant access to keyboard events as well as pointing devices. If your distribution already provides appropriate access through device-specific udev rules or ACLs, no group change is necessary. Batocera installations generally do not need this step. Do not run ArcadeDuck as root.

## Command-Line Launching

ArcadeDuck can launch recognized arcade ZIP archives directly from the command line. This is useful for cabinet frontends, shortcuts, scripts, and other launchers.

```powershell
# Launch a set directly
ArcadeDuck.exe "D:\Arcade\roms\tekken.zip"

# Launch without the main ArcadeDuck window and enter fullscreen
ArcadeDuck.exe -nogui -fullscreen "D:\Arcade\roms\tekken.zip"
```

### Launching clones from merged ROM sets

For hardware with split/merged-set support, a clone stored inside a merged parent archive is launched by passing the parent ZIP as the boot file and selecting the logical clone with `-arcadegame <id>`.

```powershell
ArcadeDuck.exe -nogui -fullscreen "D:\Arcade\roms\tekken.zip" -arcadegame tekkenac
```

In this example, `tekken.zip` is the physical parent archive and `tekkenac` is the ArcadeDuck game ID for the clone to boot. With a normal non-merged set, launch the clone ZIP directly instead.

Run `ArcadeDuck.exe -help` for the built-in option list. See the [Command-Line Launching guide](https://stilljc.github.io/ArcadeDuck-Site/docs/command-line/) for split/merged ROM-set details, supported hardware, and the complete option reference.

## ROM Manager DAT Files

**Tools > Generate DAT File...** writes DAT files for ClrMamePro, RomVault, RomCenter and other ROM managers, with BIOS and device firmware in their own sets. The same files can be written from the command line:

```powershell
ArcadeDuck.exe -exportdat "D:\DATs\ArcadeDuck-All.dat"
```

Rebuild into a new, empty folder rather than your existing collection. See the [DAT export guide](docs/dat-export.md) for every option.

## MAME Cheats

ArcadeDuck supports native **MAME XML cheats**. Cheat files are not bundled with ArcadeDuck; supply your own compatible MAME-format files in the `cheats` folder beside ArcadeDuck.

Use either the standard MAME cheat package:

```text
ArcadeDuck/
    cheats/
        cheat.7z
```

or loose XML files named with the game's **MAME shortname**:

```text
ArcadeDuck/
    cheats/
        cryptklr.xml
        tekken.xml
```

With a game running, open **Cheats > Cheat Manager** in the normal Qt interface or **Cheat List** from the fullscreen/pause menu. Clone sets can fall back to their parent's cheat definition when an exact set definition is unavailable.

ArcadeDuck also supports the per-cheat `autostart="true"` extension for persistent cheats that contain a `<script state="run">`. Such a cheat is activated automatically when the game starts; omit the attribute or set it to `false` to keep the normal manual activation behavior. This is an ArcadeDuck extension to the MAME XML format.

Cabinet outputs can also be published directly from a cheat script with a named `<output>` entry. Use one argument for the output value; ArcadeDuck forwards it through the existing cabinet output transports:

```xml
<output name="p1_recoil"><argument>temp0 > 0</argument></output>
```

Named outputs are independent of formatted cheat text. Existing `<output format="...">` entries retain their normal on-screen display behavior.

Legacy `.cht`/GameShark-style cheat files and the old Cheat Code Editor are no longer supported. Memory Scanner and Memory Watch remain separate features.

See the [MAME Cheats guide](https://stilljc.github.io/ArcadeDuck-Site/docs/cheats/) for setup, supported MAME cheat features, lookup behavior, and troubleshooting.

## Building from Source

- [Windows build instructions](docs/BUILDING_WINDOWS.md)
- [Linux build instructions](docs/BUILDING_LINUX.md)

## Community

Join the ArcadeDuck Discord: [https://discord.gg/e3ADpmY54f](https://discord.gg/e3ADpmY54f)

## Special Thanks to:

- The DuckStation developers and contributors
- Arcade1Up contributors whose *The Simpsons Bowling* work helped kick this whole thing off
- [t-dollaz](https://github.com/t-dollaz) for the intermediate *The Simpsons Bowling* / Baby Phoenix work
- The MAME developers for the hardware research, documentation, and device implementations that provide essential reference material
- Everyone testing games, reporting bugs, digging through old arcade hardware, and helping us figure out what arcade engineers were doing in the 1990s

## License

ArcadeDuck is distributed under the GNU General Public License. See [LICENSE](LICENSE) for details.
