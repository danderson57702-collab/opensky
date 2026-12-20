# OpenSKY closed beta: install

OpenSKY is an engine for the PS Vita. It has no game in it: it plays the data that **you** make,
on your own computer, from **your own installed copy** of Skyrim Special Edition. The download
holds no game files, and the data you make is for your own Vita only - please don't share it.

## Checklist

- [ ] A PS Vita or PS TV with HENkaku / Ensō and **VitaShell**
- [ ] About **9 GB free** on the Vita's memory card (an SD2Vita card is the comfortable way)
- [ ] Skyrim Special Edition or Anniversary Edition, **English**, unmodded, installed from **Steam** or GOG
      on a Windows PC or a Mac
- [ ] About **28 GB free** on that computer while the installer works (8 GB once it's done and the work folder is deleted)
- [ ] A USB cable for the Vita
- [ ] One to two hours (the computer does the work; the first time only)

## 1. Download

From this repository's **Releases** page:

| You have | Download |
|---|---|
| Any Vita | `OpenSKY_Native.vpk` |
| Windows | `opensky-data-windows.exe` |
| A Mac (Apple Silicon) | `OpenSKY-mac.zip` |

Put them in one folder on a disk with room (e.g. `C:\OpenSKY`, or a folder in your home folder on a Mac).

## 2. Start the installer

- **Windows:** double-click `opensky-data-windows.exe`. Windows may say it doesn't know the
  program (it isn't signed): *More info > Run anyway*.
- **Mac:** unzip `OpenSKY-mac.zip`, then **right-click** `Install OpenSKY.command` > **Open** > **Open**
  (only the first time; after that a double-click starts it).

The installer opens with a checklist of what's ready and what isn't, and tells you the next step:

```
 [x] Skyrim SE      C:\Program Files (x86)\Steam\steamapps\common\Skyrim Special Edition\Data
 [ ] Data made      not yet - will be made in C:\OpenSKY\OpenSKY-data
 [x] Program        C:\OpenSKY\OpenSKY_Native.vpk
 [ ] Vita           not connected: VitaShell > SELECT > ux0: (USB cable)
 [ ] Data on Vita   -
 [ ] Installed      -

 Next: step 1
```

## 3. Follow it

1. **Make the data** (menu 1). It finds the game by itself (Steam's libraries, GOG, and on a Mac
   the places CrossOver, Whisky and others keep a Windows Steam). If it can't, choose the game's
   folder (menu 2) - drag its `Data` folder into the window. This is the long part, and it says
   which step it's on. If it stops, or you stop it, choose it again: finished steps are kept.
2. **Connect the Vita:** open VitaShell, press **SELECT**, choose **ux0:**, plug in the USB cable.
   Then choose **Check again** (menu 4): the Vita line gets its tick.
3. **Copy to the Vita** (menu 3). The data goes to `ux0:data/opensky` (files already there and
   the same are skipped; every copied file is read back and compared, so a bad copy is caught
   before you play), and the program to `ux0:OpenSKY_Native.vpk`.
4. **On the Vita:** press **CIRCLE** in VitaShell to leave USB mode, go to `ux0:`, select
   `OpenSKY_Native.vpk`, press **CROSS** and install it.
5. **Close VitaShell** (hold PS, close it - an app left open in the background slows the game) and
   start **OpenSKY**.

When every line has its tick, you're done.

## Updating to a new beta

Put the new installer **in the same folder as the old one** (so it finds the data it made before)
and run it: **Make the data** redoes only what the new beta changed, then **Copy to the Vita**
copies only the files that changed. If the program is already installed, the installer updates it
in place: no need to install the .vpk again. Your saves (`ux0:data/opensky_saves`) and settings
are never touched.

## Without the menu

`--make` only makes the data; `--data "<the game's Data folder>"` says where the game is;
`--out <folder>` works on another disk; `--find` only shows what it finds. To copy by hand instead
of menu 3: copy the `opensky` folder from `OpenSKY-data` to `ux0:data/` with VitaShell (USB or FTP),
and install the .vpk.

## Tell us how it goes

What helps most:

- **The log:** `ux0:data/opensky_log.txt` (and `opensky_log_prev.txt`, the run before). It has
  frame times, any hitch over 150 ms with its cause, and - if the game freezes - where it was.
- **Options > Measure this place (15 s)** somewhere slow: the cost of each kind of thing drawn
  goes into the log.
- What you were doing, where, and your settings (Options: resolution, quality, frame lock).

## Good to know

- This is a beta of an engine in progress: the main quest plays through, many side quests don't
  exist yet, and performance on the Vita is still being worked on.
- `opensky.vpk` is the older-style build (OSKY00001, through vitaGL). It needs
  `ur0:data/libshacccg.suprx` on the Vita (the ShaRKF00D app extracts it from your console); the
  native one doesn't. Both use the same data and the same saves.
- OpenSKY is not affiliated with or endorsed by Bethesda Softworks or ZeniMax Media. You need to
  own the game; nothing here gives it to you.
