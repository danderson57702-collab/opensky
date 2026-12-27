#!/usr/bin/env python3
"""OpenSKY's installer: makes the data folder from your own installed copy of the game (Steam or GOG) and puts it
and the program on the Vita.

    python3 tools/make_data.py                (the installer: a checklist of what's ready, and a menu)
    python3 tools/make_data.py --make         (only make the data, finding the game by itself)
    python3 tools/make_data.py --data "D:\\SteamLibrary\\steamapps\\common\\Skyrim Special Edition\\Data"
    python3 tools/make_data.py --out E:\\somewhere

What it does:
  1. finds the game's Data folder (Steam's libraries, GOG's registry entry, the usual places a
     Mac keeps a Windows Steam) and checks it is a store's install with the files needed;
  2. converts it - land, places, people, quests, voices, sounds, music - into a work folder
     (about 20 GB while it works; an hour or two);
  3. leaves the folder to copy to the Vita: <out>/opensky  (about 8 GB) -> ux0:data/opensky

Nothing is downloaded and nothing leaves your machine. The folder it makes is your own copy's
data in another form: it is for your own Vita, not for passing on.

A run that stopped can be started again: finished steps are skipped (--fresh starts over).
"""
import argparse
import builtins
import glob
import os
import re
import shutil
import sys
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
FROZEN = getattr(sys, "frozen", False)  # (the one-file program made for testers: the converter is inside it)
CONVERTER = getattr(sys, "_MEIPASS", None) or os.path.join(HERE, "..", "converter")
GAME_FOLDER = "Skyrim Special Edition"
STEAM_APP = "489830"
NEEDED = ["Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm",
          "Skyrim - Animations.bsa", "Skyrim - Interface.bsa", "Skyrim - Meshes0.bsa", "Skyrim - Meshes1.bsa",
          "Skyrim - Misc.bsa", "Skyrim - Sounds.bsa", "Skyrim - Textures0.bsa", "Skyrim - Voices_en0.bsa"]
BOUNDS = ("-57", "-43", "61", "50")  # (the whole of Tamriel: tools/reexport.py's)
WORK_GB, OUT_GB = 20, 8  # (Dec 20: the work folder 19 GB, the Vita's folder 7.8 GB)
FOLDERS = ("actors/gear", "actors/head", "actors/player", "anims", "chargen", "creatures", "interiors", "items",
           "grass", "legacy", "map", "meshes", "music", "navmesh", "objects/baked", "sound", "terrain/_preview",
           "textures/_preview", "ui", "voice")


# The converter was written on a Mac: its text files are UTF-8 unless it says otherwise, with "\n"
# line ends. The same on Windows, whatever its defaults (the engine reads the files byte for byte).
_open = builtins.open


def _same_everywhere_open(file, mode="r", buffering=-1, encoding=None, errors=None, newline=None, *a, **k):
    if "b" not in mode:
        if encoding is None:
            encoding = "utf-8"
        if newline is None and any(c in mode for c in "wax+"):
            newline = "\n"
    return _open(file, mode, buffering, encoding, errors, newline, *a, **k)


def say(text=""):
    print(text, flush=True)


# ---------------------------------------------------------------- finding the game

def _steam_libraries(steamapps):
    """A Steam's own steamapps folder and the other libraries its libraryfolders.vdf names."""
    found = [steamapps]
    vdf = os.path.join(steamapps, "libraryfolders.vdf")
    if os.path.exists(vdf):
        for m in re.finditer(r'"path"\s+"([^"]+)"', _open(vdf, encoding="utf-8", errors="replace").read()):
            found.append(os.path.join(m.group(1).replace("\\\\", "\\"), "steamapps"))
    return found


def _windows_places():
    places = []
    try:
        import winreg
    except ImportError:
        return places
    for hive, key, value in ((winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam", "SteamPath"),
                             (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath"),
                             (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Valve\Steam", "InstallPath")):
        try:
            with winreg.OpenKey(hive, key) as k:
                steam = winreg.QueryValueEx(k, value)[0]
            places += _steam_libraries(os.path.join(os.path.normpath(steam), "steamapps"))
        except OSError:
            pass
    for key in (r"SOFTWARE\WOW6432Node\GOG.com\Games", r"SOFTWARE\GOG.com\Games"):  # (GOG: each game's own folder)
        try:
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key) as games:
                for i in range(winreg.QueryInfoKey(games)[0]):
                    try:
                        with winreg.OpenKey(games, winreg.EnumKey(games, i)) as g:
                            places.append(("game", winreg.QueryValueEx(g, "path")[0]))
                    except OSError:
                        pass
        except OSError:
            pass
    for drive in "CDEFGHIJ":  # (libraries the registry didn't lead to)
        for sub in (r"Program Files (x86)\Steam", r"Program Files\Steam", "Steam", "SteamLibrary", r"Games\Steam", r"Games\SteamLibrary"):
            places.append(os.path.join(drive + ":\\", sub, "steamapps"))
        places.append(("game", os.path.join(drive + ":\\", "GOG Games", "Skyrim Special Edition")))
        places.append(("game", os.path.join(drive + ":\\", "GOG Games", "Skyrim Anniversary Edition")))
    return places


def _unix_places():
    home = os.path.expanduser("~")
    places = []
    c_steam = os.path.join("drive_c", "Program Files (x86)", "Steam", "steamapps")
    patterns = [
        # a Mac running the Windows Steam: CrossOver, Whisky, Kegworks / Wineskin, GameHub, Heroic, a plain prefix
        os.path.join(home, "Library", "Application Support", "CrossOver", "Bottles", "*", c_steam),
        os.path.join(home, "Library", "Containers", "com.isaacmarovitz.Whisky", "Bottles", "*", c_steam),
        os.path.join(home, "Library", "Containers", "*", "Data", "Library", "Application Support", "*", "Bottles", "*", c_steam),
        os.path.join(home, "Applications", "*", "*.app", "Contents", "SharedSupport", "prefix", c_steam),
        os.path.join(home, "Applications", "*.app", "Contents", "SharedSupport", "prefix", c_steam),
        os.path.join(home, "GameHub", "steamapps"),
        os.path.join(home, "Games", "*", c_steam),
        os.path.join(home, ".wine", c_steam),
        os.path.join(home, "Library", "Application Support", "Steam", "steamapps"),
        # Linux (Proton installs the same Windows game)
        os.path.join(home, ".steam", "steam", "steamapps"),
        os.path.join(home, ".local", "share", "Steam", "steamapps"),
        os.path.join(home, ".var", "app", "com.valvesoftware.Steam", ".local", "share", "Steam", "steamapps"),
        # other disks
        os.path.join("/Volumes", "*", "SteamLibrary", "steamapps"),
        os.path.join("/Volumes", "*", "steamapps"),
        os.path.join("/run", "media", "*", "*", "SteamLibrary", "steamapps"),
        os.path.join("/mnt", "*", "SteamLibrary", "steamapps"),
    ]
    for p in patterns:
        for steamapps in glob.glob(p):
            places += [s for s in _steam_libraries(steamapps) if os.path.isdir(s)] or [steamapps]
    return places


def check_data(data):
    """None if `data` is the Data folder of a Steam or GOG install with all that's needed, else why not."""
    if not os.path.isfile(os.path.join(data, "Skyrim.esm")):
        return "no Skyrim.esm in it"
    game = os.path.dirname(os.path.normpath(data))
    steam = os.path.exists(os.path.join(game, "steam_api64.dll")) and os.path.exists(os.path.join(game, "SkyrimSE.exe"))
    gog = bool(glob.glob(os.path.join(game, "goggame-*.info")))
    if not (steam or gog):
        return "not a Steam or GOG install (the store's own files beside the game are missing)"
    names = {n.lower() for n in os.listdir(data)}
    missing = [n for n in NEEDED if n.lower() not in names]
    if missing:
        return "files missing: " + ", ".join(missing) + " (the English Special Edition or Anniversary Edition is needed; in Steam: Properties > Installed Files > Verify)"
    return None


def find_data():
    """The Data folders found, best first, as [(path, problem or None)]."""
    seen, out = set(), []
    for place in (_windows_places() if sys.platform == "win32" else _unix_places()):
        if isinstance(place, tuple):
            data = os.path.join(place[1], "Data")
        else:
            data = os.path.join(place, "common", GAME_FOLDER, "Data")
        key = os.path.normcase(os.path.normpath(data))
        if key in seen or not os.path.isdir(data):
            continue
        seen.add(key)
        out.append((data, check_data(data)))
    out.sort(key=lambda e: e[1] is not None)
    return out


def ask_for_data():
    say("Where is the game? Drag its Data folder (in Steam: right-click the game > Manage > Browse local")
    say("files, then the Data folder inside) into this window and press Enter. An empty line gives up.")
    while True:
        try:
            line = input("> ").strip()
        except EOFError:
            line = ""
        if not line:
            sys.exit("No game folder given.")
        line = line.strip("\"'").replace("\\ ", " ") if sys.platform != "win32" else line.strip("\"'")
        for data in (line, os.path.join(line, "Data")):
            if os.path.isdir(data) and check_data(data) is None:
                return data
        say(f"  {line}: {check_data(line) if os.path.isdir(line) else 'no such folder'}")


# ---------------------------------------------------------------- the steps

def _terrain(pack):
    import extract_terrain
    sys.argv = ["extract_terrain.py", pack, *BOUNDS]
    extract_terrain.main()


def _world(pack):
    import reexport
    reexport.run(pack)


def _grass(pack):
    sys.argv = ["extract_grass.py", pack]  # (before the import: it reads its spacing from them)
    import extract_grass
    extract_grass.main()


def _words(pack):
    import gametext
    from esm import LoadOrder
    from extract_textures import SKYRIM_DATA
    from dialogue import StringTables
    lo = LoadOrder(SKYRIM_DATA)
    if gametext.export(lo, StringTables(lo), pack) < len(gametext.KEYS):
        say("   (some of the game's words weren't found: the game shows blanks for those - please report it)")


def _menus(pack):
    import menu_fonts
    from extract_objects import write_spell_textures
    from extract_textures import open_texture_archives
    menu_fonts.write_menu_fonts(pack)
    menu_fonts.write_menu_strings(pack)
    write_spell_textures(pack, open_texture_archives())  # (the effects' sprites and the sun's glare: quick, here so an
    # update brings them without the world's hour)
    import loadscreens
    from esm import LoadOrder
    loadscreens.export(LoadOrder(loadscreens.SKYRIM_DATA), pack)  # (Skyrim's loading screens: their models appended
    # to the world's model table - so redone whenever the world is)
    import title_logo
    title_logo.export(loadscreens.SKYRIM_DATA, pack)  # (the title page: Skyrim's emblem and its menu's fog)


def _magic(pack):
    import magicfx
    import extract_sounds
    from esm import LoadOrder
    from extract_textures import SKYRIM_DATA
    magicfx.export(LoadOrder(SKYRIM_DATA), pack, SKYRIM_DATA)  # (the spells' own look: Skyrim's
    # effect models - hands, bolts, bursts, a summons' portal - and their textures)
    extract_sounds.export(pack)  # (the sounds again: the portal's own, at its marks - minutes, not the world's hour)


def _music(pack):
    import extract_music
    sys.argv = ["extract_music.py", pack, "--all"]
    extract_music.main()


def _archives(pack):
    import pack_archives
    import parallel
    for folder in pack_archives.FOLDERS:
        pack_archives.pack_folder(pack, folder, parallel.pool())


STEPS = [("land", "The land (about 10 minutes)", _terrain),
         ("world", "Places, people, quests, voices and sounds (the long one: an hour or more)", _world),
         ("grass", "Grass (Skyrim's own, per cell, as its land textures grow it)", _grass),
         ("words", "The game's words for the menus and quests", _words),
         ("menus", "The menus' lettering (the game's own fonts), the effects' sprites, the loading screens, the title page", _menus),
         ("magic", "The spells' own effects (Skyrim's models: hands, bolts, bursts, portals) and their sounds", _magic),
         ("music", "Music", _music),
         ("archives", "Packing for the Vita's card", _archives)]
# Each step's version: a beta that changes a step's making raises its number, and a data folder made before is redone
# from that step only (the others kept: an update in minutes, not the hour, when the long step is unchanged). A step
# made before versions counts as 1. beta-3: the world (dungeons' items, levers, ambush spots, drivers, distant detail,
# plants) and the packing (compressed archives). beta-5: the world again (full trees, posed - their leaves on their
# branches - grass, smoke).
# beta-3 (Dec 21: the native program's data): everything but the music - enchanted weapons' glows, dragons' combat styles,
# enemy mages' spells, Skyrim's effects, the title page, the trees and grass, ragdolls' and killmoves' data.
STEP_VERSIONS = {"land": 2, "world": 4, "words": 2, "menus": 5, "magic": 2, "grass": 1, "music": 1, "archives": 3}


def step_made(done_dir, key):
    """The version a step was made at (0: not made)."""
    path = os.path.join(done_dir, key)
    if not os.path.exists(path):
        return 0
    first = open(path).read().split()
    return int(first[0][1:]) if first and first[0].startswith("v") and first[0][1:].isdigit() else 1


def step_done(done_dir, key):
    return step_made(done_dir, key) >= STEP_VERSIONS.get(key, 1)


def free_gb(path):
    while not os.path.exists(path):
        path = os.path.dirname(path) or "."
    return shutil.disk_usage(path).free / 1e9


def copy_out(pack, out):
    """The folder for the Vita: the archives in place of the folders they hold, and the rest."""
    import pack_archives
    packed = set(pack_archives.FOLDERS)
    os.makedirs(out, exist_ok=True)
    n = size = 0
    for root, dirs, files in os.walk(pack):
        rel = os.path.relpath(root, pack)
        if rel == ".":
            dirs[:] = [d for d in dirs if d not in packed]
        dirs[:] = [d for d in dirs if d != "_preview" and not d.startswith(".")]
        for f in files:
            if f.startswith(".") or f.endswith(".tmp") or f in ("build.txt", "autotest.txt"):
                continue
            src, dst = os.path.join(root, f), os.path.join(out, rel, f)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            if not (os.path.exists(dst) and os.path.getsize(dst) == os.path.getsize(src) and os.path.getmtime(dst) >= os.path.getmtime(src)):
                shutil.copy2(src, dst)
            n, size = n + 1, size + os.path.getsize(src)
    return n, size


def wave_22k(np):
    return (np.sin(np.arange(22050, dtype=np.float32) / 22050 * 440 * 2 * np.pi) * 12000).astype(np.int16).tobytes()


def selftest():
    """Checks the program itself, with no game: every part of the converter loads, the sound coder
    and the texture coder work, and text is written the same on every system. (Run by the build.)"""
    os.environ["OPENSKY_SELFTEST"] = "1"
    import tempfile
    import numpy as np
    from PIL import Image
    import extract_objects, interiors, items, npcs, animations, esm, college, lighten_mids, relock_landscape  # noqa
    import bake_cells, navmesh, waygraph, people_combat, quests, weather, creatures, perks, worldmap  # noqa
    import extract_sounds, shouts, followers, legacy_followers, topics, stones, greybeard_words, skills  # noqa
    import title, extract_terrain, pack_archives, reexport, chargen, gear, races, crime, companions, thieves, gametext  # noqa
    import extract_music
    from textures import convert_image
    import parallel
    blocks = [bytes([n]) * 64 for n in range(32)]
    assert list(parallel.ordered(pack_archives.regroup, blocks)) == [pack_archives.regroup(b) for b in blocks], \
        "the worker processes"
    parallel.reset()
    dll = extract_music.load_adpcm()
    t = np.arange(extract_music.RATE, dtype=np.float32) / extract_music.RATE
    wave = (np.sin(t * 440 * 2 * np.pi) * 12000).astype(np.int16)
    data, snr = extract_music.encode_skmus(dll, np.stack([wave, wave], axis=1).copy())
    assert data[:4] == b"SKMU" and snr > 15, ("sound coder", snr)
    import av, io, wave  # (the audio reader: a second of sound written as a .wav and read back)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        wave_bytes = wave_22k(np)
        w.setnchannels(1), w.setsampwidth(2), w.setframerate(22050), w.writeframes(wave_bytes)
    buf.seek(0)
    with av.open(buf) as c:
        heard = sum(f.samples for f in c.decode(audio=0))
    assert heard == len(wave_bytes) // 2, ("audio reader", heard)
    tex = convert_image(Image.fromarray((np.random.rand(64, 64, 3) * 255).astype(np.uint8)), max_size=64)
    assert len(tex) > 1000, "texture coder"
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(os.path.join(d, "meshes"))
        for folder in pack_archives.FOLDERS:
            os.makedirs(os.path.join(d, folder), exist_ok=True)
        with open(os.path.join(d, "meshes", "a.txt"), "w") as f:
            f.write("caf\u00e9\nline\n")
        assert _open(os.path.join(d, "meshes", "a.txt"), "rb").read() == b"caf\xc3\xa9\nline\n", "text files"
        pack_archives.pack_folder(d, "meshes")
        assert _open(os.path.join(d, "meshes.skpak"), "rb").read(4) == b"SKPK"
        with tempfile.TemporaryDirectory() as out:
            n, _ = copy_out(d, out)
            assert n == 1 and os.path.exists(os.path.join(out, "meshes.skpak")), ("the Vita's folder", n)
    say(f"selftest: all parts load; sound coder {snr:.0f} dB; audio reader {heard} samples; texture {len(tex)} bytes; text and archives right")


# ---------------------------------------------------------------- the installer (a checklist and a menu)
# Run with nothing after it (double-clicked): what's ready and what isn't, the next step, and the steps as a menu -
# make the data, choose the game's folder, copy the data and the program to the Vita (every file read back and
# compared; files already there and the same skipped; an installed program updated in place). Its choices are kept
# in ~/.opensky/installer.json.

SETTINGS = os.path.join(os.path.expanduser("~"), ".opensky", "installer.json")
CARD_DATA = ("data", "opensky")       # (ux0:data/opensky)
CARD_LIST = ".opensky_files"          # (on the card, in that folder: what was copied - sha1, size, file)
LOCAL_LIST = ".opensky_sums"          # (beside the made folder: its files' sha1s, by size and time)


def _load_settings():
    import json
    try:
        return json.load(_open(SETTINGS, encoding="utf-8"))
    except (OSError, ValueError):
        return {}


def _save_settings(st):
    import json
    os.makedirs(os.path.dirname(SETTINGS), exist_ok=True)
    with _open(SETTINGS, "w", encoding="utf-8") as f:
        json.dump(st, f, indent=1)


def find_vitas():
    """Vita memory cards the computer sees (VitaShell's USB mode on ux0:, or the card in a reader): their roots."""
    if sys.platform == "win32":
        roots = [f"{c}:\\" for c in "DEFGHIJKLMNOPQRSTUVWXYZ"]
    elif sys.platform == "darwin":
        roots = glob.glob("/Volumes/*")
    else:
        roots = glob.glob("/media/*/*") + glob.glob("/run/media/*/*") + glob.glob("/mnt/*")
    out = []
    for r in roots:
        try:
            if os.path.isdir(os.path.join(r, "app")) and os.path.isdir(os.path.join(r, "data")) and \
                    (os.path.exists(os.path.join(r, "id.dat")) or os.path.isdir(os.path.join(r, "tai")) or
                     os.path.isdir(os.path.join(r, "VitaShell"))):
                out.append(r)
        except OSError:
            continue
    return out


def find_vpk():
    """The program to install: OpenSKY*.vpk beside this installer, or in Downloads (OpenSKY_Native's first, else the newest)."""
    base = os.path.dirname(sys.executable) if FROZEN else os.path.abspath(os.path.join(HERE, ".."))
    places = [base, os.path.join(base, "dist"), os.path.join(os.path.expanduser("~"), "Downloads")]
    found = [f for p in places for f in glob.glob(os.path.join(p, "*.vpk")) if os.path.basename(f).lower().startswith("opensky")
             and "gxmtest" not in f.lower()]
    return max(found, key=lambda f: ("native" in os.path.basename(f).lower(), os.path.getmtime(f))) if found else None
    # (the native build first: it needs no shader compiler on the Vita, and runs the world faster)


def vpk_title(vpk):
    """Its title id (OSKY0000n), from its sce_sys/param.sfo."""
    import zipfile
    try:
        with zipfile.ZipFile(vpk) as z:
            m = re.search(rb"OSKY\d{5}", z.read("sce_sys/param.sfo"))
            return m.group(0).decode() if m else None
    except (OSError, KeyError, zipfile.BadZipFile):
        return None


def _sha1(path, progress=None):
    import hashlib
    h = hashlib.sha1()
    with _open(path, "rb") as f:
        while True:
            b = f.read(1 << 20)
            if not b:
                break
            h.update(b)
            if progress:
                progress(len(b))
    return h.hexdigest()


def _read_list(path):
    out = {}
    try:
        for line in _open(path, encoding="utf-8"):
            parts = line.rstrip("\n").split("\t")
            if len(parts) >= 3:
                out[parts[-1]] = parts[:-1]
    except OSError:
        pass
    return out


def _write_list(path, rows):
    tmp = path + ".tmp"
    with _open(tmp, "w", encoding="utf-8") as f:
        for rel, vals in sorted(rows.items()):
            f.write("\t".join([*vals, rel]) + "\n")
    os.replace(tmp, path)


def _gb(n):
    return f"{n / 1e9:.1f} GB"


def _bar(done, total, what):
    pct = 100.0 * done / total if total else 100.0
    sys.stdout.write(f"\r   {what}: {pct:5.1f}%  ({_gb(done)} of {_gb(total)})   ")
    sys.stdout.flush()


def _local_sums(out):
    """{relative path: (sha1, size)} of the made folder (sha1s kept beside it while the files are unchanged)."""
    keep = _read_list(os.path.join(os.path.dirname(out), LOCAL_LIST))
    files = []
    for root, _dirs, names in os.walk(out):
        for n in names:
            full = os.path.join(root, n)
            files.append((os.path.relpath(full, out).replace("\\", "/"), full))
    total = sum(os.path.getsize(f) for _r, f in files)
    done, rows, sums = 0, {}, {}
    for rel, full in sorted(files):
        st = os.stat(full)
        old = keep.get(rel)
        if old and len(old) == 3 and old[1] == str(st.st_size) and old[2] == str(int(st.st_mtime)):
            sha = old[0]
            done += st.st_size
        else:
            def tick(n):
                nonlocal done
                done += n
            sha = _sha1(full, tick)
        _bar(done, total, "Checking the made folder")
        rows[rel] = [sha, str(st.st_size), str(int(st.st_mtime))]
        sums[rel] = (sha, st.st_size)
    say("")
    _write_list(os.path.join(os.path.dirname(out), LOCAL_LIST), rows)
    return sums


def _copy_checked(src, dst, size, progress):
    """Copies src to dst, then reads dst back: its sha1 (None: it didn't come back the same)."""
    import hashlib
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    tmp = dst + ".part"
    with _open(src, "rb") as a, _open(tmp, "wb") as b:
        while True:
            chunk = a.read(1 << 20)
            if not chunk:
                break
            b.write(chunk)
            progress(len(chunk) // 2)
        b.flush()
        os.fsync(b.fileno())
    h = hashlib.sha1()
    with _open(tmp, "rb") as b:
        while True:
            chunk = b.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
            progress(len(chunk) - len(chunk) // 2)
    if os.path.getsize(tmp) != size:
        return None
    os.replace(tmp, dst)
    return h.hexdigest()


def copy_to_vita(out, card, vpk):
    """The made folder to ux0:data/opensky (what's there and the same skipped; each copied file read back and compared),
    and the program: to ux0: to install with VitaShell, or - installed already - updated in place."""
    dest = os.path.join(card, *CARD_DATA)
    say(f"\nCopying to the Vita: {dest}")
    sums = _local_sums(out)
    os.makedirs(dest, exist_ok=True)
    listed = _read_list(os.path.join(dest, CARD_LIST))
    todo = []
    for rel, (sha, size) in sums.items():
        there = os.path.join(dest, *rel.split("/"))
        old = listed.get(rel)
        if old and old[0] == sha and os.path.exists(there) and os.path.getsize(there) == size:
            continue
        todo.append((rel, sha, size))
    need = sum(t[2] for t in todo)
    free = shutil.disk_usage(card).free
    say(f"   {len(sums)} files; {len(todo)} to copy ({_gb(need)}); the card has {_gb(free)} free")
    if need > free - 200e6:
        say(f"   Not enough room on the card: free {_gb(need - free + 200e6)} more (the card's own files - not OpenSKY's saves).")
        return False
    stale = []
    for root, _dirs, names in os.walk(dest):
        for n in names:
            rel = os.path.relpath(os.path.join(root, n), dest).replace("\\", "/")
            if rel not in sums and rel != CARD_LIST and not rel.endswith(".part"):
                stale.append(rel)
    done, t0 = 0, time.time()

    def tick(n):
        nonlocal done
        done += n
        _bar(done, need, "Copying")
    for k, (rel, sha, size) in enumerate(todo):
        there = os.path.join(dest, *rel.split("/"))
        got = _copy_checked(os.path.join(out, *rel.split("/")), there, size, tick)
        if got != sha:  # (once more: a card that answered wrong once may not twice)
            got = _copy_checked(os.path.join(out, *rel.split("/")), there, size, lambda n: None)
        if got != sha:
            say(f"\n   {rel} didn't copy right (read back different) - is the card full or failing? Copy again to retry.")
            _write_list(os.path.join(dest, CARD_LIST), listed)
            return False
        listed[rel] = [sha, str(size)]
        if k % 40 == 39:
            _write_list(os.path.join(dest, CARD_LIST), listed)
    for rel in list(listed):
        if rel not in sums:
            del listed[rel]
    _write_list(os.path.join(dest, CARD_LIST), listed)
    if todo:
        say(f"\n   copied and checked in {(time.time() - t0) / 60:.0f} min")
    if stale:
        say(f"   {len(stale)} older OpenSKY data files are on the card that this version doesn't make "
            f"(e.g. {stale[0]}). They can be removed (your saves are not in this folder).")
        if _yes("   Remove them?"):
            for rel in stale:
                try:
                    os.remove(os.path.join(dest, *rel.split("/")))
                except OSError:
                    pass
    if vpk:
        install_program(card, vpk)
    return True


def install_program(card, vpk):
    import zipfile
    title = vpk_title(vpk)
    app = os.path.join(card, "app", title) if title else None
    if app and os.path.isdir(app):  # (installed: its files replaced in place - no reinstall needed)
        with zipfile.ZipFile(vpk) as z:
            for info in z.infolist():
                if info.is_dir() or info.filename.startswith("sce_sys/"):
                    continue
                to = os.path.join(app, *info.filename.split("/"))
                os.makedirs(os.path.dirname(to), exist_ok=True)
                data = z.read(info)
                with _open(to, "wb") as f:
                    f.write(data)
                if _open(to, "rb").read() != data:
                    say(f"   {info.filename} didn't copy right - copy again, or install {os.path.basename(vpk)} in VitaShell.")
                    return False
        say(f"   The installed program ({title}) is updated: no need to install the .vpk again.")
        return True
    to = os.path.join(card, os.path.basename(vpk))
    shutil.copyfile(vpk, to)
    ok = _sha1(to) == _sha1(vpk)
    say(f"   {os.path.basename(vpk)} is on the card (ux0:{os.path.basename(vpk)})" + ("" if ok else " - BUT it read back different: copy again"))
    say("   On the Vita: in VitaShell press CIRCLE (leave USB mode), select it on ux0:, press CROSS and install it.")
    return ok


def _yes(question):
    try:
        return input(question + " [y/N] ").strip().lower().startswith("y")
    except EOFError:
        return False


def _ask(prompt):
    try:
        return input(prompt).strip()
    except EOFError:
        return "q"


def _made_state(root):
    """(made, steps to do, the folder) of a data folder at root."""
    done_dir, out = os.path.join(root, "work", ".done"), os.path.join(root, "opensky")
    todo = [t for k, t, _s in STEPS if not step_done(done_dir, k)]
    try:  # (made, and its work folder deleted since: the versions it was made at)
        import json
        was = json.load(_open(os.path.join(root, "made.json"), encoding="utf-8"))
        if all(was.get(k, 0) >= v for k, v in STEP_VERSIONS.items()):
            todo = []
    except (OSError, ValueError):
        pass
    made = not todo and os.path.isdir(out)
    return made, todo, out


def installer():
    st = _load_settings()
    while True:
        data = st.get("data")
        if not data or check_data(data):
            good = [p for p, problem in find_data() if not problem]
            data = good[0] if good else None
        root = st.get("out") or default_root()
        made, todo, out = _made_state(root)
        vpk = find_vpk()
        cards = find_vitas()
        card = cards[0] if cards else None
        on_card = None
        if card and made:
            listed = _read_list(os.path.join(card, *CARD_DATA, CARD_LIST))
            local = _read_list(os.path.join(root, LOCAL_LIST))
            on_card = bool(listed) and bool(local) and all(listed.get(r, [None])[0] == v[0] for r, v in local.items())
        title = vpk_title(vpk) if vpk else None
        installed = bool(card and title and os.path.isdir(os.path.join(card, "app", title)))

        def line(ok, what, detail):
            say(f" [{'x' if ok else ' '}] {what:<14} {detail}")
        say("\n=================================================================")
        say(" OpenSKY installer")
        say("=================================================================")
        line(data, "Skyrim SE", data or "not found - choose its folder (2)")
        line(made, "Data made", out if made else (f"not yet ({len(todo)} step{'s' * (len(todo) != 1)} to do) - "
                                                    f"{root}" if os.path.isdir(os.path.join(root, 'work')) else f"not yet - will be made in {root}"))
        line(vpk, "Program", vpk or "OpenSKY .vpk not found: download it from the release page, put it beside this installer")
        line(card, "Vita", card or "not connected: VitaShell > SELECT > ux0: (USB cable) - or the card in a reader")
        line(on_card, "Data on Vita", "copied and checked" if on_card else "not yet (3)" if card else "-")
        line(installed, "Installed", f"{title} is installed" if installed else "after copying: install the .vpk in VitaShell" if card else "-")
        nxt = "2" if not data else "1" if not made else "connect the Vita" if not card else "3" if not on_card or not installed else None
        say("")
        say(f" Next: {'step ' + nxt if nxt and nxt.isdigit() else nxt}" if nxt else
            " All done: start OpenSKY on the Vita (close VitaShell first: hold PS, close it).")
        say("")
        say(" 1) Make the data (an hour or two the first time; an update only redoes what changed)")
        say(" 2) Choose the game's folder")
        say(" 3) Copy the data and the program to the Vita")
        say(" 4) Check again (after connecting the Vita)")
        say(" 5) Choose where the data is made (now: " + root + ")")
        say(" 6) Delete the work folder (frees about 20 GB; an update then takes the full time again)")
        say(" q) Quit")
        pick = _ask("\n> ").lower()
        try:
            if pick == "1":
                if not data:
                    say("Choose the game's folder first (2).")
                    continue
                make(data, root)
            elif pick == "2":
                st["data"] = ask_for_data()
                _save_settings(st)
            elif pick == "3":
                if not made:
                    say("Make the data first (1).")
                elif not card:
                    say("No Vita found. On the Vita: VitaShell, press SELECT, choose ux0:, and connect the USB cable. Then 4.")
                else:
                    if len(cards) > 1:
                        say("More than one card: " + ", ".join(cards))
                        pick_card = _ask("Which one (its number, 1 the first)? ")
                        card = cards[int(pick_card) - 1] if pick_card.isdigit() and 0 < int(pick_card) <= len(cards) else card
                    copy_to_vita(out, card, vpk)
            elif pick == "5":
                where = _ask("Folder to make the data in (drag one here; empty: beside this installer): ").strip("\"'")
                st["out"] = os.path.abspath(where.replace("\\ ", " ")) if where else None
                if not where:
                    st.pop("out", None)
                _save_settings(st)
            elif pick == "6":
                w = os.path.join(root, "work")
                if os.path.isdir(w) and _yes(f"Delete {w}? (the folder for the Vita stays)"):
                    keep = os.path.join(root, "work", ".done")
                    for entry in os.listdir(w):
                        if os.path.join(w, entry) != keep:
                            shutil.rmtree(os.path.join(w, entry), ignore_errors=True)
                    shutil.rmtree(keep, ignore_errors=True)
                    say("Deleted.")
            elif pick in ("q", "quit", "exit"):
                return
        except SystemExit as e:
            if e.code not in (None, 0):
                say(str(e.code))
        except KeyboardInterrupt:
            say("\nStopped. Choose it again to go on from where it stopped.")


def main():
    ap = argparse.ArgumentParser(description="Makes OpenSKY's data folder from your own installed copy of the game.")
    ap.add_argument("--data", help="the game's Data folder (found by itself if not given)")
    ap.add_argument("--out", help="where to work and leave the folder (default: OpenSKY-data beside this program)")
    ap.add_argument("--fresh", action="store_true", help="start over: forget the steps already done")
    ap.add_argument("--find", action="store_true", help="only say where the game was found")
    ap.add_argument("--make", action="store_true", help="only make the data (no menu)")
    ap.add_argument("--selftest", action="store_true", help=argparse.SUPPRESS)
    args = ap.parse_args()

    builtins.open = _same_everywhere_open
    for stream in (sys.stdout, sys.stderr):  # (a console that can't show a letter shows "?" - it doesn't stop the work)
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="replace")
    sys.path[:0] = [os.path.abspath(CONVERTER), HERE]
    if not FROZEN:
        os.chdir(CONVERTER)
    if args.selftest:
        return selftest()

    if not (args.make or args.data or args.out or args.fresh or args.find):
        return installer()
    say("OpenSKY data maker")
    say("------------------")
    if args.data:
        data = args.data if os.path.isfile(os.path.join(args.data, "Skyrim.esm")) else os.path.join(args.data, "Data")
        problem = check_data(data) if os.path.isdir(data) else "no such folder"
        if problem:
            sys.exit(f"{args.data}: {problem}")
    else:
        found = find_data()
        for path, problem in found:
            say(f"found: {path}" + (f"\n   but: {problem}" if problem else ""))
        good = [p for p, problem in found if not problem]
        data = good[0] if good else None
        if args.find:
            return
        if not data:
            say("The game wasn't found in the usual places." if not found else "")
            data = ask_for_data()
    say(f"The game: {data}")
    make(data, os.path.abspath(args.out or default_root()), args.fresh)


def default_root():
    base = os.path.dirname(sys.executable) if FROZEN else os.path.abspath(os.path.join(HERE, ".."))
    return os.path.join(base, "OpenSKY-data")


def make(data, root, fresh=False):
    """Converts the game at `data` into root/opensky (root/work while it works); finished steps are kept."""
    work, out, done_dir = os.path.join(root, "work"), os.path.join(root, "opensky"), os.path.join(root, "work", ".done")
    if fresh and os.path.isdir(root):
        for d in (work, out):
            shutil.rmtree(d, ignore_errors=True)
    if sys.platform == "win32" and len(work) > 130:  # (Windows stops at 260 letters; the longest file's own are 106)
        sys.exit(f"{root}: too long a path for Windows - put the program in a short folder (C:\\OpenSKY) or give one with --out")
    todo = [s for s in STEPS if not step_done(done_dir, s[0])]
    need = OUT_GB + (WORK_GB if any(s[0] in ("land", "world") for s in todo) else 0)
    have = free_gb(root)
    say(f"Working in: {root}  ({have:.0f} GB free; about {need} GB needed)")
    if have < need and not os.path.exists(os.path.join(done_dir, "world")):
        sys.exit(f"Not enough room: free {need - have:.0f} GB more, or give another disk with --out")
    os.makedirs(done_dir, exist_ok=True)
    for folder in FOLDERS:  # (a pack's folders: the converter's parts each expect the others' to be there)
        os.makedirs(os.path.join(work, *folder.split("/")), exist_ok=True)

    os.environ["SKYRIM_DATA"] = data
    t0 = time.time()
    redone = world_redone = False
    for i, (key, title, step) in enumerate(STEPS):
        if step_done(done_dir, key) and not (key == "archives" and redone) and not (key in ("menus", "magic") and world_redone):
            # (packing follows any step redone; the loading screens' models follow the world's model table)
            say(f"[{i + 1}/{len(STEPS) + 1}] {title}: done before")
            continue
        if step_made(done_dir, key):
            say(f"\n[{i + 1}/{len(STEPS) + 1}] {title} (made by an older version: redone)")
        else:
            say(f"\n[{i + 1}/{len(STEPS) + 1}] {title}")
        t = time.time()
        step(work)
        import parallel
        parallel.reset()  # (every file written before the step counts as done)
        redone = True
        world_redone = world_redone or key in ("world", "grass")  # (each writes the model table the menus' step appends to)
        _open(os.path.join(done_dir, key), "w").write(f"v{STEP_VERSIONS.get(key, 1)} " + time.strftime("%Y-%m-%d %H:%M\n"))
        say(f"   ({(time.time() - t) / 60:.0f} min)")
    say(f"\n[{len(STEPS) + 1}/{len(STEPS) + 1}] The folder for the Vita")
    n, size = copy_out(work, out)
    import json
    with _open(os.path.join(root, "made.json"), "w", encoding="utf-8") as f:
        json.dump(STEP_VERSIONS, f)
    say(f"""
Done in {(time.time() - t0) / 60:.0f} minutes: {n} files, {size / 1e9:.1f} GB

   {out}

Next: connect the Vita (VitaShell: SELECT, ux0:, USB cable) and choose "Copy to the Vita" in the
installer's menu - or copy that folder to ux0:data/opensky yourself and install the .vpk.
This data is your own copy's: for your own Vita only - please don't pass it on.""")


if __name__ == "__main__":
    import multiprocessing
    multiprocessing.freeze_support()  # (the one-file program: a worker process starts here too, and must not run the installer)
    try:
        main()
    except SystemExit as e:
        if e.code not in (None, 0):
            say(str(e.code) if not isinstance(e.code, int) else "")
        code = e.code if isinstance(e.code, int) else (1 if e.code else 0)
    except KeyboardInterrupt:
        say("\nStopped. Run it again to go on from the last finished step.")
        code = 1
    except BaseException:
        traceback.print_exc()
        say("\nSomething went wrong. Please send the lines above with your report.")
        code = 1
    else:
        code = 0
    if FROZEN and sys.stdin and sys.stdin.isatty():  # (a double-clicked program: keep its window open)
        try:
            input("\nPress Enter to close.")
        except EOFError:
            pass
    sys.exit(code)
