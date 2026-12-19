# ROM Manager DAT Files

ArcadeDuck can write DAT files that describe every ROM set, BIOS and device
firmware archive it uses. ROM managers such as ClrMamePro, RomVault,
RomCenter, SabreTools and Romulus read these files to check, rebuild and
rename a collection so that every archive matches what ArcadeDuck expects.

The DAT files are generated from the game database built into ArcadeDuck, so
they always match the version you run. They contain names, sizes and
checksums only, never ROM data.

## Keep your collection safe

ROM managers can rename, rebuild, move and delete files. Before you point one
at a DAT:

- Rebuild into a **new, empty folder**. Do not use your existing ROM folder as
  the rebuild or fix destination until you have checked the result.
- Keep a backup of any collection you scan in place.
- Turn off any "remove unneeded files" or "delete" option until you have
  checked a scan report.
- ArcadeDuck writes NVRAM, flash and save data under its own data folder.
  These files are not part of any DAT and should never be placed in a ROM
  folder.

## Generating DAT files

### From ArcadeDuck

Choose **Tools > Generate DAT File...**.

- **Systems**: tick the systems to include. **Select All** and **Clear All**
  change every system at once. Nothing is written while no system is ticked.
- **Games**: *All games*, or *Working games only*. Working only leaves out
  every game the database does not mark as working, including games marked
  not working, preliminary or unknown.
- **CHD Games**: include every game, leave out rhythm and music games that
  need a CHD (most of them are large System 573 and Twinkle titles), or leave
  out every game that needs a CHD.
- **Set Layout**: *Non-merged* (recommended), *Full Non-merged*, *Split* or *Merged*. See
  [Set layouts](#set-layouts).
- **Include optional device firmware**: firmware for peripherals that games
  run without, such as the System 573 sub-boards and the Cyber Lead LED board.
- **Output**: one combined DAT file, one DAT file per system, or both, written
  to the chosen folder.

The dialog shows how many games, sets, ROMs and CHDs the DAT will contain
before you write it, and asks before replacing existing files.

### From the command line

The command line writes exactly the same files as the dialog with the same
options, then exits without opening a window. It returns exit code 0 on
success and 1 on any error, so it can be used from scripts.

```powershell
# Every system, all games, non-merged
ArcadeDuck.exe -exportdat "D:\DATs\ArcadeDuck-All.dat"

# Working games for two systems, one DAT per system
ArcadeDuck.exe -datsystems konami_system573,namco_system12 -datworkingonly -exportdatdir "D:\DATs\Systems"

# The full release set described below
ArcadeDuck.exe -exportdatpackage "D:\DATs\ArcadeDuck-DATs"
```

| Option | Meaning |
| --- | --- |
| `-exportdat <file>` | Write one combined DAT file. |
| `-exportdatdir <folder>` | Write one DAT file per selected system. |
| `-exportdatpackage <folder>` | Write the release set: All, Working, No-CHD-Rhythm and No-CHD DATs, plus `Systems\<system>.dat`. Other options are ignored. |
| `-datsystems <ids>` | Comma-separated system ids. Every system when omitted. |
| `-datworkingonly` | Working games only. |
| `-datnochdrhythm` | Leave out rhythm games that need a CHD. |
| `-datnochd` | Leave out every game that needs a CHD. |
| `-datsplit` | Split layout instead of non-merged. |
| `-datmerged` | Merged layout instead of non-merged. |
| `-datfullnonmerged` | Standalone game archives containing the required BIOS and applicable device firmware. |
| `-datnooptionalfirmware` | Leave out optional device firmware. |

System ids are the ones used in the database, for example `konami_gv`,
`konami_system573`, `namco_system10`, `namco_system12`, `capcom_zn2` and
`taito_gnet`. Relative paths are resolved from the current folder, and
missing folders are created.

On Linux without a desktop session, for example over SSH or in a build job,
set `QT_QPA_PLATFORM=offscreen` before running the command line.

## What the DAT files contain

The files use the Logiqx XML format with `<game>` entries, which all of the
ROM managers above read.

- **One set per archive.** Each set is named after the archive ArcadeDuck
  looks for, so `tekken3` describes `tekken3.zip`. Except in Full Non-merged
  DATs, clones refer to their parent with `cloneof` when it is included.
- **BIOS archives are separate sets** (except in Full Non-merged DATs) marked `isbios="yes"`, such as
  `sys573`, `konamigv`, `coh1000c` and `namcoc76`. Games refer to their BIOS
  with `romof` and do not repeat the BIOS files inside their own archive.
- **Device firmware archives are separate sets** outside the Full Non-merged layout. They are listed once, and
  only when a selected game uses them. System 573 sub-board firmware
  (`k573_dio`, `k573kara`, `k573mcr`, `k573msu`, `k573npu`) and the Cyber Lead
  LED board (`namco_cyberlead_led`) are optional.
- **CHDs** are listed as `<disk>` entries of the game that uses them.
  ArcadeDuck reads a game's CHDs from a folder named after the set beside the
  archive, for example `ddrmax\` next to `ddrmax.zip`.
- **Bad and missing dumps** are marked with `status="baddump"` and
  `status="nodump"`. A nodump entry describes a chip that has never been
  dumped; ROM managers will not ask you to find it.
- **Alternate dumps.** ArcadeDuck accepts a second known dump of a few
  files, such as `u0119.bin` and `u0120.bin` in `tondemo`. The DAT format has
  no way to list two checksums for one file, so the DAT lists the standard
  dump and names the alternate in a comment. A ROM manager reports the
  alternate files as wrong and does not rebuild them; ArcadeDuck still runs
  the set.
- When a filter leaves out a clone's parent in the non-merged layout, the
  clone is written as a standalone set with a comment explaining why.

Output is deterministic: generating the same DAT twice with the same
ArcadeDuck version gives identical files. The header records the ArcadeDuck
version and a fingerprint of the game database instead of a date.

### Set layouts

- **Non-merged** (recommended): every game archive holds all of its own
  files. Clones work without their parent. BIOS and device firmware stay in
  their own archives. This is how ArcadeDuck expects sets by default.
- **Full Non-merged**: each game archive contains the game ROMs, its required
  BIOS (including the BIOS variant and board-specific firmware) and the device
  firmware it uses. Optional device firmware is included only when enabled.
  There are no separate BIOS/device sets or parent dependencies. Clone
  relationships are recorded in comments instead of archive dependency attributes.
  CHDs remain separate in their game folders. Per-system DAT filenames have a
  `-Full-Non-Merged.dat` suffix.
- **Split**: a clone archive holds only the files that differ from its
  parent, and the parent must be present. ArcadeDuck looks in the parent
  archive for the rest.
- **Merged**: there are no clone archives. Each clone's own files are stored
  inside its parent's archive, as in a merged MAME collection. ArcadeDuck
  finds them there, including files the ROM manager puts in a folder named
  after the clone. Clone CHDs go in the parent's CHD folder.

In the split and merged layouts, a selected clone always brings its parent
into the DAT, even if a filter would leave the parent out. Both list clones
with `merge` attributes; the DAT header tells the ROM manager which layout to
build. BIOS and device firmware stay in their own archives except in the Full
Non-merged layout. Existing separate BIOS archives remain supported when loading games.

To launch a clone from a merged parent archive, see the README.

An existing collection in any layout can be the source for a rebuild: ROM
managers find files by checksum, including clone files inside merged parent
archives.

### ROM manager notes

- **ClrMamePro**'s rebuilder writes ROM archives but does not copy CHDs. Copy
  each CHD folder into the game folder yourself; the scanner then checks
  them.
- **SabreTools** 1.3.0 keeps the parent's files in clone archives even with
  the split DAT, so use the non-merged DAT with it.

## BIOS and firmware locations

For layouts with separate firmware, put BIOS and device firmware archives in the
ArcadeDuck **BIOS** folder
(**Settings > Folders**). Games go in a game folder. With Full Non-merged games the separate archives
below are not required. ArcadeDuck finds:

| Archive | Used by | Required |
| --- | --- | --- |
| `sys573.zip` | Konami System 573 | Yes |
| `konamigv.zip` | Konami GV | Yes |
| `gq863.zip` | Konami Twinkle | Yes |
| `namcoc76.zip` | Namco System 11 | Yes |
| `coh*.zip` | Sony ZN-1 and ZN-2 boards (Capcom, Taito, Tecmo and others) | Yes |
| `k573_dio.zip`, `k573kara.zip`, `k573mcr.zip`, `k573msu.zip`, `k573npu.zip` | System 573 sub-boards | No |
| `namco_cyberlead_led.zip` | Cyber Lead cabinet LED board, System 10 and System 12 | No |

### Cyber Lead LED firmware

`namco_cyberlead_led.zip` contains one file, `cl1-leda.ic5` (262,144 bytes,
CRC32 `5717e05f`). Games run normally without it. With it, and with the Cyber
Lead LED setting turned on, ArcadeDuck emulates the cabinet LED display.
ArcadeDuck also accepts a loose `cl1-leda.ic5` in the BIOS folder.

Games can reprogram the LED board. ArcadeDuck keeps that per game under its
own NVRAM folder (`nvram\<set>\cl1-leda.ic5`) and never changes the archive.
That saved copy is not factory firmware and is not part of any DAT.

## Release package

Each release can include `ArcadeDuck-DATs-<version>.zip`:

| File | Contents |
| --- | --- |
| `ArcadeDuck-All.dat` | Every game, BIOS and device firmware set |
| `ArcadeDuck-Working.dat` | Working games only |
| `ArcadeDuck-No-CHD-Rhythm.dat` | Every game except rhythm games that need a CHD |
| `ArcadeDuck-No-CHD.dat` | Games that need no CHD |
| `Systems\<system>.dat` | One file per system, every game |

All of them use the non-merged layout with optional firmware included.

## Checking the exporter (developers)

`scripts/check_dat_export.py` runs the command-line exporter with every
option combination and compares each DAT, set by set, with an independent
reading of `data/resources/arcadedb.yaml`. It also checks the XML, the release
layout, exit codes, determinism and the Cyber Lead set, and compares
per-system summaries with `scripts/dat_export_fixtures.json`. It needs Python
3.9 and PyYAML, which end users never need.

```powershell
python scripts/check_dat_export.py --exe bin\x64\ArcadeDuck.exe
```

When a database change is meant to change the DAT files, run it once with
`--update-fixtures` and review the fixture diff.
