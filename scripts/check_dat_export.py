#!/usr/bin/env python3
"""Checks the ROM manager DAT files ArcadeDuck writes.

Runs the ArcadeDuck command-line exporter with every filter and layout combination and compares each DAT,
set by set and file by file, with what arcadedb.yaml describes. It also checks the XML structure, determinism,
per-system output, the release package layout, exit codes and the Cyber Lead LED firmware set, and compares
per-system summaries with stored fixtures.

Developer tool only: it needs Python 3.9+ and PyYAML. End users never need it.

  python scripts/check_dat_export.py --exe bin/x64/ArcadeDuck.exe
  python scripts/check_dat_export.py --exe bin/x64/ArcadeDuck.exe --update-fixtures
  python scripts/check_dat_export.py --exe bin/x64/ArcadeDuck.exe --community-dat path/to/other.dat
"""

import argparse
import hashlib
import json
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

try:
    import yaml
except ImportError:
    sys.exit("PyYAML is required: python -m pip install pyyaml")

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_DATABASE = ROOT / "data" / "resources" / "arcadedb.yaml"
DEFAULT_FIXTURES = Path(__file__).resolve().parent / "dat_export_fixtures.json"
DOCTYPE = ('<!DOCTYPE datafile PUBLIC "-//Logiqx//DTD ROM Management Datafile//EN" '
           '"http://www.logiqx.com/Dats/datafile.dtd">')

CYBERLEAD_SET = "namco_cyberlead_led"
CYBERLEAD_ROM = ("cl1-leda.ic5", 262144, "5717e05f", "61d61338e1bb414af32dbdc1e24d54c02fb9196e")

CRC_RE = re.compile(r"^[0-9a-f]{8}$")
SHA1_RE = re.compile(r"^[0-9a-f]{40}$")


class Failures:
    def __init__(self):
        self.items = []
        self.checks = 0

    def check(self, condition, message):
        self.checks += 1
        if not condition:
            self.items.append(message)
        return condition


# ---------------------------------------------------------------------------------------------------------------------
# Expected content, derived from the database independently of the exporter.
# ---------------------------------------------------------------------------------------------------------------------


def stem(archive):
    return archive.rsplit(".", 1)[0] if "." in archive else archive


def hex_crc(value):
    if value is None:
        return None
    return "%08x" % int(str(value), 16)


def property_tokens(game, name):
    value = (game.get("properties") or {}).get(name, "")
    return [t.strip().lower() for t in str(value).split(",") if t.strip()]


class Database:
    def __init__(self, path):
        self.data = yaml.safe_load(path.read_text(encoding="utf-8"))
        self.systems = self.data["systems"]
        self.games = self.data["games"]
        self.shared_firmware = self.data.get("deviceFirmware") or {}

    def system_ids(self):
        return list(self.systems.keys())

    def bios(self, system_id):
        return self.systems[system_id].get("bios")

    @staticmethod
    def is_rhythm(game):
        return str(game.get("genre", "")).split("/")[0].strip().lower() == "rhythm"

    @staticmethod
    def requires_chd(game):
        return any(m.get("type", "").startswith("chd_") and m.get("required", True) for m in game.get("media") or [])

    @staticmethod
    def bios_variant(game):
        if game["system"] == "konami_system573":
            return (game.get("properties") or {}).get("biosVariant", "std")
        if game["system"] == "capcom_zn1":
            return "j"
        return ""

    def game_firmware(self, game):
        system = self.systems[game["system"]]
        result = []
        if system.get("bios"):
            result.append(("bios", game["system"], system["bios"]))
        for firmware_id, firmware in (system.get("deviceFirmware") or {}).items():
            if self.uses(game, firmware_id, firmware):
                result.append((firmware_id, game["system"], firmware))
        for firmware_id, firmware in self.shared_firmware.items():
            if self.uses(game, firmware_id, firmware):
                result.append((firmware_id, None, firmware))
        return result

    @staticmethod
    def uses(game, firmware_id, firmware):
        prop = firmware.get("gameProperty")
        if not prop:
            return False
        wanted = str(firmware.get("gameValue", firmware_id)).lower()
        return wanted in property_tokens(game, prop)


def rom_entry(rom, merge=None):
    nodump = rom.get("crc32") is None and not rom.get("sha1")
    status = "nodump" if nodump else ("baddump" if rom.get("badDump") else None)
    return {
        "size": int(rom["size"]),
        "crc": None if nodump else hex_crc(rom.get("crc32")),
        "sha1": None if nodump else (rom.get("sha1") or "").lower() or None,
        "status": status,
        "merge": merge,
    }


def nodump_entry(rom):
    return {"size": int(rom["size"]), "crc": None, "sha1": None, "status": "nodump", "merge": None}


def add_rom(roms, name, entry):
    # The first of several same-named entries wins, matching ROM manager behaviour.
    roms.setdefault(name.lower(), (name, entry))


def expected_game(db, game_id):
    game = db.games[game_id]
    bios = db.bios(game["system"]) or {}
    bios_files = {(int(r["size"]), r["sha1"].lower()) for r in bios.get("roms", []) if r.get("sha1")}
    bios_undumped = {r["name"].lower() for r in bios.get("undumpedRoms", [])}
    roms = {}
    for rom in game.get("roms") or []:
        if rom.get("sha1") and (int(rom["size"]), rom["sha1"].lower()) in bios_files:
            continue
        if not rom.get("required", True):
            continue
        add_rom(roms, rom["name"], rom_entry(rom))
    for rom in game.get("undumpedRoms") or []:
        if rom["name"].lower() in bios_undumped or not rom.get("required", True):
            continue
        add_rom(roms, rom["name"], nodump_entry(rom))

    disks = {}
    for media in game.get("media") or []:
        if not media.get("type", "").startswith("chd_") or not media.get("required", True):
            continue
        name = stem(media["name"]) if media["name"].lower().endswith(".chd") else media["name"]
        disks[name] = {"sha1": media["sha1"].lower(), "status": "baddump" if media.get("badDump") else None,
                       "merge": None}
    for media in game.get("undumpedMedia") or []:
        if media.get("required", True):
            disks[media["name"]] = {"sha1": None, "status": "nodump", "merge": None}
    return {"roms": dict(roms.values()), "disks": disks}


def expected_dat(db, options):
    systems = options["systems"]
    selected = []
    for game_id, game in db.games.items():
        if game["system"] not in systems:
            continue
        if options["working"] and game.get("status") != "working":
            continue
        if options["chd"] == "none" and db.requires_chd(game):
            continue
        if options["chd"] == "rhythm" and db.requires_chd(game) and db.is_rhythm(game):
            continue
        selected.append(game_id)

    chosen = set(selected)
    if options["layout"] in ("split", "merged"):
        i = 0
        while i < len(selected):
            parent = db.games[selected[i]].get("parent")
            if parent and parent not in chosen:
                chosen.add(parent)
                selected.append(parent)
            i += 1

    sets = {}
    for game_id in selected:
        game = db.games[game_id]
        entry = expected_game(db, game_id)
        parent = game.get("parent")
        bios = db.bios(game["system"])
        if options["layout"] == "fullnonmerged":
            entry["cloneof"] = entry["romof"] = None
            roms = {name.lower(): (name, rom) for name, rom in entry["roms"].items()}
            variant = db.bios_variant(game)
            for kind, _, firmware in db.game_firmware(game):
                if firmware.get("optional") and not options["optional_firmware"]:
                    continue
                for rom in firmware.get("roms") or []:
                    if (kind == "bios" and variant and rom.get("biosVariant") and
                            rom["biosVariant"].lower() != variant.lower()):
                        continue
                    add_rom(roms, rom["name"], rom_entry(rom))
                for rom in firmware.get("undumpedRoms") or []:
                    if rom.get("required", True):
                        add_rom(roms, rom["name"], nodump_entry(rom))
            entry["roms"] = dict(roms.values())
        elif parent and parent in chosen:
            entry["cloneof"] = entry["romof"] = stem(db.games[parent]["archive"])
        else:
            entry["cloneof"] = None
            entry["romof"] = stem(bios["archive"]) if bios else None
        entry["isbios"] = False
        sets[stem(game["archive"])] = entry

    if options["layout"] in ("split", "merged"):
        for entry in sets.values():
            if not entry["cloneof"]:
                continue
            parent = sets[entry["cloneof"]]
            for rom in entry["roms"].values():
                if rom["status"] == "nodump":
                    continue
                for parent_name, parent_rom in parent["roms"].items():
                    if parent_rom["status"] != "nodump" and (parent_rom["size"], parent_rom["sha1"]) == (
                            rom["size"], rom["sha1"]):
                        rom["merge"] = parent_name
                        break
            for disk in entry["disks"].values():
                if disk["status"] == "nodump":
                    continue
                for parent_name, parent_disk in parent["disks"].items():
                    if parent_disk["status"] != "nodump" and parent_disk["sha1"] == disk["sha1"]:
                        disk["merge"] = parent_name
                        break

    if options["layout"] == "fullnonmerged":
        return sets

    for game_id in selected:
        for kind, _, firmware in db.game_firmware(db.games[game_id]):
            if firmware.get("optional") and not options["optional_firmware"]:
                continue
            name = stem(firmware["archive"])
            if name in sets:
                continue
            roms = {}
            for rom in firmware.get("roms") or []:
                add_rom(roms, rom["name"], rom_entry(rom))
            for rom in firmware.get("undumpedRoms") or []:
                if rom.get("required", True):
                    add_rom(roms, rom["name"], nodump_entry(rom))
            sets[name] = {"roms": dict(roms.values()), "disks": {}, "cloneof": None, "romof": None,
                          "isbios": kind == "bios"}
    return sets


# ---------------------------------------------------------------------------------------------------------------------
# DAT parsing and checks.
# ---------------------------------------------------------------------------------------------------------------------


def parse_dat(path):
    tree = ET.parse(path)
    sets = {}
    order = []
    for game in (e for e in tree.getroot() if e.tag in ("game", "machine")):
        name = game.get("name")
        order.append(name)
        roms = {}
        for rom in game.findall("rom"):
            roms[rom.get("name")] = {"size": int(rom.get("size")), "crc": rom.get("crc"), "sha1": rom.get("sha1"),
                                     "status": rom.get("status"), "merge": rom.get("merge")}
        disks = {}
        for disk in game.findall("disk"):
            disks[disk.get("name")] = {"sha1": disk.get("sha1"), "status": disk.get("status"),
                                       "merge": disk.get("merge")}
        sets[name] = {"roms": roms, "disks": disks, "cloneof": game.get("cloneof"), "romof": game.get("romof"),
                      "isbios": game.get("isbios") == "yes",
                      "rom_count": len(game.findall("rom")), "disk_count": len(game.findall("disk"))}
    return tree.getroot(), sets, order


def check_structure(f, path, label):
    raw = path.read_bytes()
    f.check(not raw.startswith(b"\xef\xbb\xbf"), f"{label}: has a UTF-8 BOM")
    f.check(b"\r" not in raw, f"{label}: has CR line endings")
    text = raw.decode("utf-8")
    f.check(text.startswith('<?xml version="1.0" encoding="UTF-8"?>\n' + DOCTYPE + "\n"),
            f"{label}: XML declaration or DOCTYPE missing")
    root, sets, order = parse_dat(path)
    header = root.find("header")
    f.check(header is not None, f"{label}: no header")
    if header is not None:
        for field in ("name", "description", "version", "author", "homepage", "url", "comment"):
            f.check(header.findtext(field), f"{label}: header <{field}> empty")
        f.check(header.find("date") is None, f"{label}: header has a date, so output is not reproducible")
        f.check(header.find("clrmamepro") is not None and header.find("romcenter") is not None,
                f"{label}: clrmamepro/romcenter header elements missing")
    biosmode = header.find("romcenter").get("biosmode") if header is not None and header.find("romcenter") is not None else None
    f.check(order == sorted(order, key=str.lower), f"{label}: sets are not sorted")
    f.check(len(order) == len(set(n.lower() for n in order)), f"{label}: duplicate set names")
    descriptions = [g.findtext("description", "").lower() for g in root.findall("game")]
    f.check(len(descriptions) == len(set(descriptions)), f"{label}: duplicate set descriptions")
    for name, entry in sets.items():
        f.check(entry["rom_count"] == len(entry["roms"]), f"{label}: {name} lists a ROM name twice")
        f.check(entry["disk_count"] == len(entry["disks"]), f"{label}: {name} lists a disk name twice")
        for target in (entry["cloneof"], entry["romof"]):
            f.check(target is None or target in sets, f"{label}: {name} refers to missing set {target}")
        for rom_name, rom in entry["roms"].items():
            if rom["status"] == "nodump":
                f.check(rom["crc"] is None and rom["sha1"] is None, f"{label}: {name}/{rom_name} nodump has hashes")
            else:
                f.check(rom["crc"] and CRC_RE.match(rom["crc"]), f"{label}: {name}/{rom_name} bad CRC {rom['crc']}")
                f.check(rom["sha1"] and SHA1_RE.match(rom["sha1"]), f"{label}: {name}/{rom_name} bad SHA-1")
            f.check(rom_name.lower() != "cl1-leda.ic5" or name == CYBERLEAD_SET or biosmode == "unmerged",
                    f"{label}: {name} contains the Cyber Lead LED firmware")
        for disk_name, disk in entry["disks"].items():
            f.check(not disk_name.lower().endswith(".chd"), f"{label}: {name}/{disk_name} disk name keeps .chd")
            if disk["status"] != "nodump":
                f.check(disk["sha1"] and SHA1_RE.match(disk["sha1"]), f"{label}: {name}/{disk_name} bad SHA-1")
    return root, sets


def compare_sets(f, label, actual, expected):
    missing = sorted(set(expected) - set(actual))
    extra = sorted(set(actual) - set(expected))
    f.check(not missing, f"{label}: missing sets {missing[:10]}")
    f.check(not extra, f"{label}: unexpected sets {extra[:10]}")
    for name in sorted(set(actual) & set(expected)):
        a, e = actual[name], expected[name]
        for key in ("cloneof", "romof", "isbios"):
            f.check(a[key] == e[key], f"{label}: {name} {key} is {a[key]!r}, expected {e[key]!r}")
        f.check(a["roms"] == e["roms"], f"{label}: {name} ROMs differ: " + describe_diff(a["roms"], e["roms"]))
        f.check(a["disks"] == e["disks"], f"{label}: {name} disks differ: " + describe_diff(a["disks"], e["disks"]))


def describe_diff(actual, expected):
    parts = []
    for name in sorted(set(actual) | set(expected)):
        if actual.get(name) != expected.get(name):
            parts.append(f"{name}: {actual.get(name)} != {expected.get(name)}")
    return "; ".join(parts[:4])


def summary_digest(sets):
    lines = []
    for name in sorted(sets):
        entry = sets[name]
        lines.append(f"{name}|{entry['cloneof']}|{entry['romof']}|{entry['isbios']}")
        for rom_name in sorted(entry["roms"]):
            r = entry["roms"][rom_name]
            lines.append(f" r|{rom_name}|{r['size']}|{r['crc']}|{r['sha1']}|{r['status']}|{r['merge']}")
        for disk_name in sorted(entry["disks"]):
            d = entry["disks"][disk_name]
            lines.append(f" d|{disk_name}|{d['sha1']}|{d['status']}|{d['merge']}")
    return hashlib.sha1("\n".join(lines).encode("utf-8")).hexdigest()


def summarize(sets):
    roms = [r for s in sets.values() for r in s["roms"].values()]
    disks = [d for s in sets.values() for d in s["disks"].values()]
    return {
        "sets": len(sets),
        "bios_sets": sum(1 for s in sets.values() if s["isbios"]),
        "roms": sum(1 for r in roms if r["status"] != "nodump"),
        "disks": sum(1 for d in disks if d["status"] != "nodump"),
        "nodump": sum(1 for r in roms if r["status"] == "nodump") + sum(1 for d in disks if d["status"] == "nodump"),
        "baddump": sum(1 for r in roms if r["status"] == "baddump") + sum(1 for d in disks if d["status"] == "baddump"),
        "digest": summary_digest(sets),
    }


# ---------------------------------------------------------------------------------------------------------------------
# Running the exporter.
# ---------------------------------------------------------------------------------------------------------------------


class Exporter:
    def __init__(self, exe):
        self.exe = str(Path(exe).resolve())

    def run(self, *args):
        try:
            result = subprocess.run([self.exe, *args], cwd=str(Path(self.exe).parent), capture_output=True,
                                    text=True, encoding="utf-8", errors="replace", timeout=120)
        except subprocess.TimeoutExpired:
            # A dialog waiting for input counts as a failure: exports must run unattended.
            return -1, "timed out"
        return result.returncode, result.stdout + result.stderr


# Layout: (clrmamepro forcemerging, romcenter rommode) in the DAT header.
LAYOUTS = {"nonmerged": ("none", "unmerged"), "split": ("split", "split"), "merged": ("full", "merged"),
           "fullnonmerged": ("none", "unmerged")}


def cli_args(options, db):
    args = []
    if options["systems"] != db.system_ids():
        args += ["-datsystems", ",".join(options["systems"])]
    if options["working"]:
        args.append("-datworkingonly")
    if options["chd"] == "rhythm":
        args.append("-datnochdrhythm")
    elif options["chd"] == "none":
        args.append("-datnochd")
    if options["layout"] == "split":
        args.append("-datsplit")
    elif options["layout"] == "merged":
        args.append("-datmerged")
    elif options["layout"] == "fullnonmerged":
        args.append("-datfullnonmerged")
    if not options["optional_firmware"]:
        args.append("-datnooptionalfirmware")
    return args


def make_options(db, **kwargs):
    options = {"systems": db.system_ids(), "working": False, "chd": "all", "layout": "nonmerged",
               "optional_firmware": True}
    options.update(kwargs)
    return options


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", required=True, help="ArcadeDuck executable with the -exportdat options")
    parser.add_argument("--database", default=str(DEFAULT_DATABASE))
    parser.add_argument("--fixtures", default=str(DEFAULT_FIXTURES))
    parser.add_argument("--update-fixtures", action="store_true", help="rewrite the per-system fixture file")
    parser.add_argument("--community-dat", action="append", default=[],
                        help="another DAT to compare against (report only, never a failure)")
    parser.add_argument("--keep", help="write the generated DATs here instead of a temporary folder")
    args = parser.parse_args()

    db = Database(Path(args.database))
    exporter = Exporter(args.exe)
    f = Failures()
    work = Path(args.keep).resolve() if args.keep else Path(tempfile.mkdtemp(prefix="arcadeduck dat ü "))
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)

    # Every combination of the game, CHD, layout and firmware options for the whole database.
    matrix = []
    for working in (False, True):
        for chd in ("all", "rhythm", "none"):
            for layout in LAYOUTS:
                matrix.append(make_options(db, working=working, chd=chd, layout=layout))
    matrix.append(make_options(db, optional_firmware=False))
    for working in (False, True):
        for chd in ("all", "rhythm", "none"):
            matrix.append(make_options(db, working=working, chd=chd, layout="fullnonmerged", optional_firmware=False))
    matrix.append(make_options(db, systems=["namco_system10"]))
    matrix.append(make_options(db, systems=["konami_system573", "namco_system12"], working=True, layout="split"))
    matrix.append(make_options(db, systems=["taito_gnet", "capcom_zn2"], working=True, layout="merged"))
    matrix.append(make_options(db, systems=["capcom_zn1"], chd="none", optional_firmware=False))

    generated = {}
    for index, options in enumerate(matrix):
        label = "dat%02d %s" % (index, " ".join(cli_args(options, db)) or "(defaults)")
        path = work / f"matrix {index:02d}.dat"
        code, output = exporter.run(*cli_args(options, db), "-exportdat", str(path))
        if not f.check(code == 0 and path.exists(), f"{label}: export failed ({code}): {output.strip()}"):
            continue
        root, sets = check_structure(f, path, label)
        compare_sets(f, label, sets, expected_dat(db, options))
        header = root.find("header")
        if header is not None and header.find("clrmamepro") is not None and header.find("romcenter") is not None:
            f.check((header.find("clrmamepro").get("forcemerging"), header.find("romcenter").get("rommode"))
                    == LAYOUTS[options["layout"]], f"{label}: header merge mode does not match the layout")
            expected_biosmode = "unmerged" if options["layout"] == "fullnonmerged" else "split"
            f.check(header.find("romcenter").get("biosmode") == expected_biosmode,
                    f"{label}: BIOS merge mode does not match the layout")
        generated[index] = (options, sets, path)

    # Determinism: the same options give the same bytes.
    if 0 in generated:
        again = work / "matrix 00 again.dat"
        exporter.run("-exportdat", str(again))
        f.check(again.exists() and again.read_bytes() == generated[0][2].read_bytes(),
                "two exports with the same options differ")

    standalone = next(((options, sets, path) for options, sets, path in generated.values()
                       if options == make_options(db, layout="fullnonmerged")), None)
    if f.check(standalone is not None, "no Full Non-Merged DAT was generated"):
        options, sets, path = standalone
        again = work / "full nonmerged again.dat"
        exporter.run(*cli_args(options, db), "-exportdat", str(again))
        f.check(again.exists() and again.read_bytes() == path.read_bytes(),
                "two Full Non-Merged exports differ")
        f.check(set(sets) == {stem(game["archive"]) for game in db.games.values()},
                "Full Non-Merged DAT contains non-game sets or omits games")

    # Filters never leave a game that should have been removed.
    for options, sets, _ in generated.values():
        label = " ".join(cli_args(options, db)) or "(defaults)"
        for name, entry in sets.items():
            game = db.games.get(name)
            if game is None:
                continue
            if options["chd"] == "none" and options["layout"] in ("nonmerged", "fullnonmerged"):
                f.check(not entry["disks"], f"{label}: {name} has disks")

    # Cyber Lead LED firmware: one standalone set, the exact file, only when a selected game uses it.
    full = generated.get(0, (None, {}, None))[1]
    led = full.get(CYBERLEAD_SET)
    if f.check(led is not None, "Cyber Lead LED firmware set missing from the full DAT"):
        f.check(list(led["roms"]) == [CYBERLEAD_ROM[0]], f"Cyber Lead set lists {list(led['roms'])}")
        rom = led["roms"].get(CYBERLEAD_ROM[0], {})
        f.check((rom.get("size"), rom.get("crc"), rom.get("sha1")) == CYBERLEAD_ROM[1:],
                f"Cyber Lead ROM is {rom}")
        f.check(not led["isbios"] and led["romof"] is None and not led["disks"], "Cyber Lead set has extra links")
    for options, sets, _ in generated.values():
        uses = any(db.uses(db.games[n], CYBERLEAD_SET, db.shared_firmware[CYBERLEAD_SET])
                   for n in sets if n in db.games)
        if options["layout"] == "fullnonmerged":
            f.check(CYBERLEAD_SET not in sets, "Full Non-Merged DAT has a standalone Cyber Lead archive")
            for name, entry in sets.items():
                game = db.games.get(name)
                if not game:
                    continue
                expected = options["optional_firmware"] and db.uses(
                    game, CYBERLEAD_SET, db.shared_firmware[CYBERLEAD_SET])
                f.check((CYBERLEAD_ROM[0] in entry["roms"]) == expected,
                        f"{name}: embedded Cyber Lead firmware presence is wrong")
                f.check(not entry["cloneof"] and not entry["romof"] and not entry["isbios"] and
                        not any(rom["merge"] for rom in entry["roms"].values()) and
                        not any(disk["merge"] for disk in entry["disks"].values()),
                        f"{name}: Full Non-Merged set has a dependency")
        else:
            f.check((CYBERLEAD_SET in sets) == (uses and options["optional_firmware"]),
                    f"{cli_args(options, db)}: Cyber Lead set presence is wrong")

    # Per-system DATs: same sets as single-system combined exports, and together they cover every game.
    per_system = work / "per system"
    code, output = exporter.run("-exportdatdir", str(per_system))
    f.check(code == 0, f"per-system export failed: {output.strip()}")
    covered = set()
    fixtures = {}
    for system_id in db.system_ids():
        files = [p for p in per_system.glob("*.dat")
                 if f"Systems: {system_id}." in p.read_text(encoding="utf-8")]
        has_games = any(g["system"] == system_id for g in db.games.values())
        if not f.check(len(files) == (1 if has_games else 0), f"{system_id}: {len(files)} per-system DATs"):
            continue
        if not files:
            continue
        _, sets = check_structure(f, files[0], files[0].name)
        compare_sets(f, files[0].name, sets, expected_dat(db, make_options(db, systems=[system_id])))
        covered |= {n for n in sets if n in db.games}
        fixtures[system_id] = {"file": files[0].name, **summarize(sets)}
    f.check(covered == {stem(g["archive"]) for g in db.games.values()}, "per-system DATs do not cover every game")

    # Full Non-Merged per-system exports have distinct filenames and the same standalone contents.
    standalone_dir = work / "full nonmerged per system"
    code, output = exporter.run("-datfullnonmerged", "-exportdatdir", str(standalone_dir))
    f.check(code == 0, f"Full Non-Merged per-system export failed: {output.strip()}")
    covered = set()
    for system_id in db.system_ids():
        files = [p for p in standalone_dir.glob("*.dat")
                 if f"Systems: {system_id}." in p.read_text(encoding="utf-8")]
        expected = expected_dat(db, make_options(db, systems=[system_id], layout="fullnonmerged"))
        if not f.check(len(files) == (1 if expected else 0), f"{system_id}: wrong Full Non-Merged DAT count"):
            continue
        if not files:
            continue
        f.check(files[0].name.endswith("-Full-Non-Merged.dat"), f"{system_id}: wrong Full Non-Merged filename")
        _, sets = check_structure(f, files[0], files[0].name)
        compare_sets(f, files[0].name, sets, expected)
        covered |= set(sets)
    f.check(covered == {stem(g["archive"]) for g in db.games.values()}, "Full Non-Merged per-system DATs omit games")

    # Genre classification behind the rhythm filter. Step Champ is a party game, not a rhythm game.
    rhythm_options = make_options(db, chd="rhythm")
    rhythm_dat = next((sets for options, sets, _ in generated.values() if options == rhythm_options), None)
    if f.check(rhythm_dat is not None, "no default no-CHD-rhythm DAT was generated"):
        f.check("stepchmp" in rhythm_dat and not db.is_rhythm(db.games["stepchmp"]),
                "stepchmp is treated as a rhythm game")
        fixtures["@rhythm-filter"] = {
            "rhythm_games": sorted(stem(g["archive"]) for g in db.games.values() if db.is_rhythm(g)),
            "no_chd_rhythm": summarize(rhythm_dat),
        }

    fixture_path = Path(args.fixtures)
    if args.update_fixtures:
        fixture_path.write_text(json.dumps(fixtures, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(f"Updated {fixture_path}")
    elif fixture_path.exists():
        stored = json.loads(fixture_path.read_text(encoding="utf-8"))
        for system_id in sorted(set(stored) | set(fixtures)):
            f.check(stored.get(system_id) == fixtures.get(system_id),
                    f"{system_id}: per-system DAT changed from the fixture "
                    f"({stored.get(system_id)} -> {fixtures.get(system_id)}); "
                    "run with --update-fixtures if the database change is intended")
    else:
        f.check(False, f"fixture file {fixture_path} not found; run with --update-fixtures")

    # Release package layout.
    package = work / "package"
    code, output = exporter.run("-exportdatpackage", str(package))
    if f.check(code == 0, f"release package export failed: {output.strip()}"):
        for name in ("ArcadeDuck-All.dat", "ArcadeDuck-Working.dat", "ArcadeDuck-No-CHD-Rhythm.dat",
                     "ArcadeDuck-No-CHD.dat"):
            f.check((package / name).exists(), f"release package lacks {name}")
        f.check(sorted(p.name for p in (package / "Systems").glob("*.dat")) ==
                sorted(fx["file"] for fx in fixtures.values() if "file" in fx),
                "release package Systems/ differs from per-system")
        if 0 in generated and (package / "ArcadeDuck-All.dat").exists():
            f.check((package / "ArcadeDuck-All.dat").read_bytes() == generated[0][2].read_bytes(),
                    "release package All DAT differs from the default export")

    # Errors are reported through the exit code and leave no file behind.
    bad = work / "unknown system.dat"
    code, _ = exporter.run("-datsystems", "no_such_system", "-exportdat", str(bad))
    f.check(code != 0 and not bad.exists(), "an unknown system id did not fail the export")
    code, _ = exporter.run("-exportdat")
    f.check(code != 0, "-exportdat without a file name did not fail")

    for community in args.community_dat:
        compare_community(db, full, Path(community))

    print(f"{f.checks} checks, {len(f.items)} failures. Output in {work}")
    for item in f.items[:200]:
        print("FAIL:", item)
    if not args.keep and not f.items:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if f.items else 0


def compare_community(db, ours, path):
    """Reports how another DAT differs. Differences are expected and never fail the check."""
    _, theirs, _ = parse_dat(path)
    their_games = set(theirs)
    print(f"\nCommunity DAT {path.name}: {len(their_games)} sets, ours {len(ours)}")
    print("  only in ours:", ", ".join(sorted(set(ours) - their_games)[:40]))
    print("  only in theirs:", ", ".join(sorted(their_games - set(ours))[:40]))
    mismatched = []
    for name in sorted(set(ours) & their_games):
        ours_files = {(r["size"], r["sha1"]) for r in ours[name]["roms"].values() if r["sha1"]}
        their_files = {(r["size"], r["sha1"]) for r in theirs[name]["roms"].values() if r["sha1"]}
        missing = ours_files - their_files
        if missing:
            mismatched.append(f"{name} ({len(missing)})")
    print(f"  sets where they lack one of our ROM files: {len(mismatched)}", ", ".join(mismatched[:20]))
    extra = []
    for name in sorted(set(ours) & their_games):
        ours_files = {(r["size"], r["sha1"]) for r in ours[name]["roms"].values() if r["sha1"]}
        their_files = {(r["size"], r["sha1"]) for r in theirs[name]["roms"].values() if r["sha1"]}
        if their_files - ours_files:
            extra.append(f"{name} ({len(their_files - ours_files)})")
    print(f"  sets where they list ROM files we leave out: {len(extra)}", ", ".join(extra[:20]))
    their_disks = sum(len(s["disks"]) for s in theirs.values())
    their_bad = sum(1 for s in theirs.values() for d in s["disks"].values() if d["status"] == "baddump")
    print(f"  disks: theirs {their_disks} ({their_bad} baddump), ours "
          f"{sum(len(s['disks']) for s in ours.values())} "
          f"({sum(1 for s in ours.values() for d in s['disks'].values() if d['status'] == 'baddump')} baddump)")
    print(f"  romof links: theirs {sum(1 for s in theirs.values() if s['romof'])}, "
          f"ours {sum(1 for s in ours.values() if s['romof'])}")


if __name__ == "__main__":
    sys.exit(main())
