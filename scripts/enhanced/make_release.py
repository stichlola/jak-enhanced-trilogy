"""Jak Enhanced Trilogy: the release ZIP for players (nothing to build or install).

    python scripts/enhanced/make_release.py [--bin out/build/Release-static/bin] [--version v1.0] [--installer]
    python scripts/enhanced/make_release.py --light [--version v1.0]
    python scripts/enhanced/make_release.py --light --platform linux --bin <folder> [--version v1.0]

--light makes Enhanced Light instead, the mod for OpenGOAL's launcher (mods.json): the same programs
and data/ at the ZIP's root (the launcher unpacks it into its own mod folder and runs the extractor
itself), with data/enhanced-light switching the single-game build on (enhanced_light.h), and none of
the trilogy's own launcher, report and update scripts.

--platform linux (with --light only) makes linux-jak-enhanced-light-<version>.tar.gz from the programs
of the Linux build (gk, goalc, extractor), laid out as OpenGOAL's own Linux releases
(.github/scripts/releases/extract_build_unix.sh). --bin: a folder with them side by side, or in game/,
goalc/ and decompiler/ as linux-build-clang.yaml uploads them. .github/workflows/enhanced-light-linux.yaml
runs it.

Lays out what OpenGOAL's own releases have (.github/scripts/releases/extract_build_windows.sh):
gk.exe, goalc.exe and extractor.exe (the statically linked build: no runtime DLLs), and next to them
data/ with the decompiler's config, the game code, the assets, the shaders and the custom levels; the
programs find data/ by themselves. Plus the one-click launcher and the ISO folder.

What goes in: the files tracked by git, so nothing from the games (extracted data, HD textures made
from the game's own, settings) can slip into it, plus HANDMADE: the folders made by hand with Tripo,
which stay out of git and are copied from the disk (the release stops if one is missing).

What a player can edit (SHIPPED: the main world) goes in data/shipped in the trilogy's release, with
a manifest of hashes, and the launcher puts it in place file by file (apply_shipped.ps1), keeping
what the player changed. In Enhanced Light it stays in its place: OpenGOAL's launcher deletes a mod's
folder at each version anyway.
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NAME = "Jak-Enhanced-Trilogy"
LIGHT_NAME = "Jak-Enhanced-Light"
# (not in Enhanced Light: the launcher there is OpenGOAL's, and the HD textures need Python)
FULL_ONLY = {"scripts/enhanced/hd_setup.py", "scripts/enhanced/hd_textures.py", "scripts/enhanced/pbr_maps.py",
             "scripts/enhanced/minimap_maps.py", "scripts/enhanced/update.ps1",
             "scripts/enhanced/report.ps1", "scripts/enhanced/apply_shipped.ps1",
             "scripts/enhanced/refresh_models.ps1", "scripts/enhanced/add_to_steam.ps1",
             "scripts/enhanced/launcher.ps1", "scripts/enhanced/ask.ps1",
             "scripts/enhanced/whatsnew.ps1"}
DATA = [
    "decompiler/config",
    "goal_src",
    "game/assets",
    "game/graphics/opengl_renderer/shaders",
    "custom_assets",
    "scripts/enhanced/hd_setup.py",  # the HD textures, made by the player (the launcher asks)
    "scripts/enhanced/hd_textures.py",
    "scripts/enhanced/pbr_maps.py",  # the normal and roughness maps, after the 4x upscale (hd_setup runs it)
    "scripts/enhanced/minimap_maps.py",
    "scripts/enhanced/update.ps1",  # a new release installed over this one (the launcher asks)
    "scripts/enhanced/apply_shipped.ps1",  # the main world put in place, keeping the player's edits
    "scripts/enhanced/refresh_models.ps1",  # the levels holding new replacement models made again
    "scripts/enhanced/report.ps1",  # the report window (a crash opens it, the menu button too)
    "scripts/enhanced/add_to_steam.ps1",  # the setup's "Add to Steam"
    "scripts/enhanced/launcher.ps1",  # the launcher without its console: status window, errors in windows
    "scripts/enhanced/whatsnew.ps1",  # what changed, in the update question
    "scripts/enhanced/ask.ps1",  # the launcher's questions in windows (a new version, the HD textures)
]
# Made by hand with Tripo, kept out of git (.gitignore), in every release: a folder and how many files
# it has to hold at least. Only what is known to be Tripo's or hand-made goes on this list: not
# texture_remade/level-default-pris (tools/ai_textures/repaint_jak.py computes it from the game's own
# textures), not scenery/game_* (taken from the disc by the editor).
HANDMADE = [
    ("custom_assets/jak3/texture_remade/_all", 1),  # tools/tripo/tasks.json in jak3-ue5: tex-*, tex2-*
    ("custom_assets/jak3/merc_replacements", 2),  # the same file: spargus_market
    ("custom_assets/upscale-models", 3),  # 4x-GameAI for ncnn (WTFPL, its README): .bin out of git
]
# in those folders but made from the game's own data, so never in a release: the HD Hellcat
# (scripts/enhanced/hellcat_hd.py rebuilds the game's model)
NOT_HANDMADE = ["hellcat-lod0.*"]
# The replacement models every player gets are the ones scenery.json names (tracked in git, so in the
# release with custom_assets): checked to be there. The editor's own Tripo kits live outside the repo
# (local/editor-kit, EDITOR_KIT_DIR in EnhancedEditor.cpp) and never ship.
SCENERY_JSON = ["custom_assets/jak3/scenery/scenery.json"]
# What the player can edit in the game (F4): placed_path, manual_lights_path, grass_paint, kTerrain
# (the terrain's pictures, which the Terrain window replaces) in the source
SHIPPED = [
    "game/assets/enhanced/placed.json",
    "game/assets/enhanced/lights.json",
    "game/assets/enhanced/grass_paint",
    "custom_assets/jak3/scenery/rock_detail.png",
    "custom_assets/jak3/scenery/ground_detail.png",
    "custom_assets/jak3/scenery/sand_fine.png",
    "custom_assets/jak3/scenery/sand_coarse.png",
    "custom_assets/jak3/scenery/sand_crust.png",
]
# the sources of the programs: a program older than these isn't what the commit says
PROGRAM_SOURCES = ["game", "common", "decompiler", "goalc"]
WINDOWS_PROGRAMS = ["gk.exe", "goalc.exe", "extractor.exe", "decompiler.exe"]
# (as OpenGOAL's own Linux releases, no decompiler) and the folder each has in the CI's artifact
LINUX_PROGRAMS = {"gk": "game", "goalc": "goalc", "extractor": "decompiler"}


def git(*args):
    return subprocess.run(["git", *args], cwd=ROOT, check=True, capture_output=True).stdout


def tracked(folder):
    return [f for f in git("ls-files", "-z", folder).decode().split("\0") if f]


def find_programs(bin_dir, linux):
    """The programs to ship. Stops if one is missing, or is Windows' in a Linux package."""
    if not linux:
        return [bin_dir / exe for exe in WINDOWS_PROGRAMS]
    programs = []
    for name, folder in LINUX_PROGRAMS.items():
        path = next((p for p in (bin_dir / name, bin_dir / folder / name) if p.is_file()), None)
        if not path:
            sys.exit(f"{name}: neither in {bin_dir} nor in its {folder}/. Stopped: --bin wants the Linux build's")
        with path.open("rb") as f:
            if f.read(2) == b"MZ":
                sys.exit(f"{path} is a Windows program. Stopped: --bin wants the Linux build's")
        programs.append(path)
    return programs


def warn_if_stale(folders, programs):
    """What's going in that isn't the commit: this copies the working tree, not HEAD."""
    dirty = [line for line in git("status", "--porcelain", "--", *folders, *PROGRAM_SOURCES).decode().splitlines()
             if not line.startswith("??")]
    if dirty:
        print(f"WARNING: {len(dirty)} files with uncommitted changes (the release takes them as they are now):")
        for line in dirty[:30]:
            print("   ", line)
    last = int(git("log", "-1", "--format=%ct", "--", *PROGRAM_SOURCES).decode().strip())
    for exe in programs:
        if exe.stat().st_mtime < last:
            print(f"WARNING: {exe} is older than the last commit to its sources: build it again")


def unix_line_ends(dest, folders):
    """A Windows checkout has CRLF in the files git keeps with LF: back to git's bytes."""
    for folder in folders:
        for line in git("ls-files", "--eol", "-z", folder).decode().split("\0"):
            info, _, rel = line.partition("\t")
            if info.startswith("i/lf") and "w/lf" not in info:
                target = dest / "data" / rel
                target.write_bytes(target.read_bytes().replace(b"\r\n", b"\n"))


def extract_handmade(package, to):
    """HANDMADE's folders out of an earlier package (they aren't in git, so a CI checkout lacks them)."""
    with zipfile.ZipFile(package) as z:
        for info in z.infolist():
            rel = info.filename[info.filename.find("data/") + 5:]
            if info.is_dir() or ".." in rel or not rel.startswith(tuple(f + "/" for f, _ in HANDMADE)):
                continue
            target = to / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(z.read(info))


def write_tar(path, dest):
    """The Linux package: no top folder, the programs executable (Windows' disk has no such bit)."""
    def entry(info):
        info.uid = info.gid = 0
        info.uname = info.gname = ""
        info.mode = 0o755 if info.isdir() or info.name in LINUX_PROGRAMS else 0o644
        return info
    with tarfile.open(path, "w:gz", compresslevel=9) as tar:
        for f in sorted(dest.rglob("*")):
            tar.add(f, f.relative_to(dest).as_posix(), recursive=False, filter=entry)


def copy_handmade(dest, root=ROOT):
    """Fails loudly: a release without them would look like one, and lack the models."""
    count = 0
    for folder, at_least in HANDMADE:
        source = root / folder
        files = sorted(f for f in source.rglob("*") if f.is_file()
                       and not any(f.match(p) for p in NOT_HANDMADE)) if source.is_dir() else []
        if len(files) < at_least:
            sys.exit(f"{folder}: {len(files)} files, at least {at_least} expected. Stopped: this release "
                     "would miss what's made by hand")
        taken = sum(f.stat().st_size for f in files)
        for f in files:
            target = dest / "data" / f.relative_to(root)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(f, target)
            count += 1
        print(f"{folder}: {len(files)} files, {taken / 1e6:.1f} MB")
    for rel in SCENERY_JSON:
        # (the models it names: in git, so already copied with custom_assets)
        folder = (ROOT / rel).parent
        names = re.findall(r'"([\w.-]+\.glb)"', (ROOT / rel).read_text(encoding="utf-8"))
        missing = sorted(n for n in set(names) if not (dest / "data" / folder.relative_to(ROOT) / n).exists())
        if missing:
            sys.exit(f"{rel}: models not in the release: {', '.join(missing)}. Stopped: add them to git")
        print(f"{rel}: {len(set(names))} replacement models, all in")
    return count


def drop_missing_models(dest):
    """Objects of the main world whose model doesn't ship (the editor's imports from the disc, game_*
    in .gitignore) would be nothing but a warning in the player's log."""
    path = dest / "data/game/assets/enhanced/placed.json"
    placed = json.loads(path.read_text(encoding="utf-8"))
    for game, objects in placed.items():
        scenery = dest / "data/custom_assets" / game / "scenery"
        missing = sorted({o["model"] for o in objects if not (scenery / o["model"]).exists()})
        if missing:
            print(f"WARNING: placed.json ({game}): left out objects with no model in the release: "
                  + ", ".join(f"{m} ({sum(o['model'] == m for o in objects)})" for m in missing))
            placed[game] = [o for o in objects if o["model"] not in missing]
    path.write_text(json.dumps(placed, indent=1), encoding="utf-8", newline="\n")


def file_key(rel, data):
    """As apply_shipped.ps1 compares them: line ends alike in text."""
    if rel.endswith(".json"):
        data = data.replace(b"\r\n", b"\n")
    return hashlib.sha256(data).hexdigest()


def earlier_keys(rel):
    """Every version the file ever had in git (each release's is among them)."""
    keys = set()
    for commit in git("log", "--format=%H", "--", rel).decode().split():
        show = subprocess.run(["git", "show", f"{commit}:{rel}"], cwd=ROOT, capture_output=True)
        if show.returncode == 0:
            keys.add(file_key(rel, show.stdout))
    return keys


def move_to_shipped(dest, version):
    """data/shipped/<path> and its manifest (see apply_shipped.ps1)."""
    data = dest / "data"
    shipped = data / "shipped"
    files = {}
    for item in SHIPPED:
        place = data / item
        for f in sorted(place.rglob("*")) if place.is_dir() else [place]:
            if not f.is_file():
                continue
            rel = f.relative_to(data).as_posix()
            key = file_key(rel, f.read_bytes())
            target = shipped / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.move(str(f), target)
            files[rel] = {"sha256": key, "previous": sorted(earlier_keys(rel) - {key})}
        if place.is_dir():
            shutil.rmtree(place)
    (shipped / "manifest.json").write_text(json.dumps({"version": version, "files": files}, indent=1),
                                           encoding="utf-8", newline="\n")
    print(f"data/shipped: {len(files)} files the player can edit")


def make_patch(dest, old_zip, out, version):
    """<NAME>-<version>-patch-<old version>.zip: only the files new or changed since the old release
    (by size and CRC, the ZIP's own), plus data/removed.txt for those it had and this one hasn't.
    update.ps1 takes it when the player has exactly that version, the whole ZIP otherwise."""
    old_version = old_zip.stem[len(NAME) + 1:]
    with zipfile.ZipFile(old_zip) as z:
        old = {i.filename[len(NAME) + 1:]: (i.file_size, i.CRC) for i in z.infolist()
               if i.filename.startswith(NAME + "/") and not i.is_dir()}
    changed, new_files = [], set()
    for f in sorted(dest.rglob("*")):
        if not f.is_file():
            continue
        rel = f.relative_to(dest).as_posix()
        new_files.add(rel)
        data = f.read_bytes()
        if old.get(rel) != (len(data), zlib.crc32(data)):
            changed.append(f)
    removed = sorted(set(old) - new_files)
    path = out / f"{NAME}-{version}-patch-{old_version}.zip"
    path.unlink(missing_ok=True)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for f in changed:
            z.write(f, Path(NAME) / f.relative_to(dest))
        z.writestr(f"{NAME}/data/removed.txt", "\n".join(removed) + "\n")
    print(f"patch from {old_version}: {len(changed)} files changed, {len(removed)} removed; "
          f"{path} ({path.stat().st_size / 1e6:.0f} MB)")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--bin", type=Path, default=ROOT / "out/build/Release-static/bin")
    parser.add_argument("--version", default="")
    parser.add_argument("--out", type=Path, default=ROOT / "out/release")
    parser.add_argument("--installer", action="store_true", help="also the setup .exe (Inno Setup 6)")
    parser.add_argument("--light", action="store_true", help="Enhanced Light, the OpenGOAL launcher mod")
    parser.add_argument("--platform", choices=["windows", "linux"], default="windows",
                        help="linux: Enhanced Light's .tar.gz, with the Linux build's gk, goalc and"
                             " extractor from --bin (only with --light)")
    parser.add_argument("--handmade-from", type=Path,
                        help="an earlier release's ZIP to take the HANDMADE folders from, where the disk"
                             " hasn't them (CI)")
    parser.add_argument("--notes", type=Path, help="the release notes, in the package as CHANGELOG.md")
    parser.add_argument("--patch-from", type=Path, nargs="+", default=[],
                        help="earlier releases' ZIPs: also a patch from each (make_patch), so that a"
                             " player of any of them downloads only what changed")
    parser.add_argument("--skip-shader-check", action="store_true",
                        help="don't stop on shader errors (check_shaders.py: glslang, ASCII only)")
    args = parser.parse_args()
    linux = args.platform == "linux"
    if linux and not args.light:
        parser.error("--platform linux is for --light only")
    if linux and args.bin == parser.get_default("bin"):
        parser.error("--platform linux needs --bin, the folder of the Linux build's programs")

    # every script the shipped scripts run (HERE / "x.py", "x.ps1") is shipped too: a release once left
    # out pbr_maps.py and every update stopped at the HD textures' 74%
    shipped = {Path(d).name for d in DATA if d.startswith("scripts/enhanced/")}
    for d in [d for d in DATA if d.startswith("scripts/enhanced/")]:
        text = (ROOT / d).read_text(encoding="utf-8", errors="replace")
        for name in set(re.findall(r'HERE\s*/\s*"([\w.-]+\.(?:py|ps1))"', text)):
            if name not in shipped:
                sys.exit(f"ERROR: {d} runs {name}, which isn't in DATA (make_release.py): add it")

    # every shader compiled by Khronos' reference compiler and ASCII only, as AMD's driver wants them
    # (NVIDIA's lets through what AMD refuses: a release once wouldn't start on AMD cards)
    if not args.skip_shader_check:
        check = subprocess.run([sys.executable, str(ROOT / "scripts/enhanced/check_shaders.py")], cwd=ROOT)
        if check.returncode != 0:
            sys.exit("shader check failed (see above); --skip-shader-check to package anyway")

    folders = [d for d in DATA if not (args.light and d in FULL_ONLY)]
    programs = find_programs(args.bin, linux)
    warn_if_stale(folders, programs)

    name = (LIGHT_NAME if args.light else NAME) + ("-linux" if linux else "")
    dest = args.out / name
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    for exe in programs:
        shutil.copy2(exe, dest / exe.name)

    count = 0
    for folder in folders:
        for rel in tracked(folder):
            target = dest / "data" / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / rel, target)
            count += 1
    if linux:
        unix_line_ends(dest, folders)
    if args.handmade_from:
        with tempfile.TemporaryDirectory() as tmp:
            extract_handmade(args.handmade_from, Path(tmp))
            count += copy_handmade(dest, Path(tmp))
    else:
        count += copy_handmade(dest)
    drop_missing_models(dest)
    (dest / "data/launcher").mkdir(parents=True, exist_ok=True)
    shutil.copy2(ROOT / ".github/scripts/releases/error-code-metadata.json",
                 dest / "data/launcher/error-code-metadata.json")
    (dest / "data/log").mkdir(exist_ok=True)
    # the launcher compiles the games again when this changes (an update over an old folder)
    rev = subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=ROOT, capture_output=True,
                         text=True).stdout.strip()
    version = f"{args.version or 'dev'}-{rev}"
    (dest / "data/VERSION").write_text(version, encoding="ascii")
    if args.notes:
        (dest / "CHANGELOG.md").write_text(f"# {args.version or 'dev'}\n\n" + args.notes.read_text(encoding="utf-8"),
                                           encoding="utf-8", newline="\n")

    if args.light:
        (dest / "data/enhanced-light").write_text(
            "Enhanced Light: the single-game build (common/util/enhanced_light.h)\n", encoding="ascii")
        # (named as jakmods.dev's mod list reads a release: windows-*.zip, and metadata.json with the
        # games; its tags are semantic versions, v0.13.0)
        zip_path = args.out / (f"{args.platform}-{LIGHT_NAME.lower()}{'-' + args.version if args.version else ''}"
                               + (".tar.gz" if linux else ".zip"))
        zip_path.unlink(missing_ok=True)
        (args.out / "metadata.json").write_text(json.dumps({"supportedGames": ["jak1", "jak2", "jak3"]}),
                                                encoding="ascii")
        if linux:
            write_tar(zip_path, dest)
        else:
            with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
                for f in sorted(dest.rglob("*")):
                    # (no top folder: the launcher wants gk.exe and data/ at the root)
                    z.write(f, f.relative_to(dest))
        print(f"{count} data files; {zip_path} ({zip_path.stat().st_size / 1e6:.0f} MB)")
        return

    move_to_shipped(dest, version)
    for bat in ("Jak Enhanced Trilogy.bat", "Report a problem.bat"):
        # CRLF whatever the checkout has (cmd's labels and goto break with LF)
        text = (ROOT / bat).read_bytes().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
        (dest / bat).write_bytes(text)
    (dest / "ISO").mkdir()
    shutil.copy2(ROOT / "ISO/PUT-YOUR-ISO-FILES-HERE.txt", dest / "ISO/PUT-YOUR-ISO-FILES-HERE.txt")
    (dest / "README.txt").write_text(
        "Jak Enhanced Trilogy " + args.version + "\r\n\r\n"
        "1. Put your own disc images (.iso) in the ISO folder: Jak and Daxter: The Precursor Legacy,\r\n"
        "   Jak II, Jak 3 (one, two or all three).\r\n"
        "2. Double-click \"Jak Enhanced Trilogy.bat\" (no console: windows say what it does, and its\r\n"
        "   messages are in data\\log\\launcher.log; JAK_ENHANCED_CONSOLE=1 shows them in a console).\r\n\r\n"
        "The first time you play a game it extracts your disc (20-40 minutes, only once), then asks\r\n"
        "whether to make the HD textures from it (optional: 30 minutes to 2 hours a game).\r\n"
        "In the game: F1 (or \\, or Select + R3 on a pad) opens the Enhanced menu; Select (View on an\r\n"
        "Xbox pad) or N opens the nap window: Jak sleeps the hours away while the world runs fast.\r\n\r\n"
        "Something wrong? If the game crashes, a report window opens by itself: one click sends it.\r\n"
        "Feedback any time: \"Send feedback\" in the Enhanced menu, or \"Report a problem.bat\".\r\n\r\n"
        "Free and unofficial: no donations of any kind are accepted for this project.\r\n\r\n"
        "Credits: Motion capture: ACCAD, The Ohio State University, CC BY 3.0 (Ashelin's kick).\r\n\r\n"
        "https://github.com/stichlola/jak-enhanced-trilogy\r\n", encoding="ascii")

    zip_path = args.out / f"{NAME}{'-' + args.version if args.version else ''}.zip"
    zip_path.unlink(missing_ok=True)
    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for f in sorted(dest.rglob("*")):
            z.write(f, Path(NAME) / f.relative_to(dest))
    print(f"{count} data files; {zip_path} ({zip_path.stat().st_size / 1e6:.0f} MB)")
    for old_zip in args.patch_from:
        make_patch(dest, old_zip, args.out, args.version)

    if args.installer:
        # Setup-Jak-Enhanced-Trilogy-<version>.exe from the same folder (installer.iss)
        iscc = Path(os.environ.get("LOCALAPPDATA", "")) / "Programs/Inno Setup 6/ISCC.exe"
        if not iscc.exists():
            iscc = Path(os.environ.get("ProgramFiles(x86)", "")) / "Inno Setup 6/ISCC.exe"
        # (the programs' size: the installer's window adds it to the games' in "Needs N GB")
        prog_mb = sum(f.stat().st_size for f in dest.rglob("*") if f.is_file()) // (1024 * 1024) + 1
        subprocess.run([str(iscc), "/Q", f"/DMyVersion={args.version or 'dev'}", f"/DSrc={dest}", f"/DProgMB={prog_mb}",
                        f"/O{args.out}", str(ROOT / "scripts/enhanced/installer.iss")], check=True)
        for exe in args.out.glob("Setup-*.exe"):
            print(f"{exe} ({exe.stat().st_size / 1e6:.0f} MB)")


if __name__ == "__main__":
    sys.exit(main())
