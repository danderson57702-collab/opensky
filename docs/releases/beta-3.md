# OpenSKY beta 3

> **Updated Dec 20:** `OpenSKY_Native.vpk` was replaced with two fixes: looking at the sun with Sun rays on no longer
> whites out the screen, and followers (Lydia) no longer climb walls into the sky during dragon fights (nor go for a
> dragon still in the air). The older-style `opensky.vpk` was
> removed, so there is now one program. If you downloaded beta 3 earlier, download `OpenSKY_Native.vpk` again and
> install it over the old one (your data doesn't need remaking).

**New install:** a single installer for Windows and Mac with a checklist. It makes the data,
copies it to the Vita (checking every file), and installs the program. See **BETA.md**.

**Make the data again.** Almost every step changed since beta 2, so run the new installer from the
same folder as the old one and choose *Make the data*. It redoes the changed parts (most of it this
time: about an hour), then *Copy to the Vita* copies only what changed.

## Downloads

| File | What |
|---|---|
| `OpenSKY_Native.vpk` | The program (**new: the native build**, app OSKY00003; no `libshacccg.suprx` needed) |
| `opensky-data-windows.exe` | The installer for Windows |
| `OpenSKY-mac.zip` | The installer for a Mac (Apple Silicon): `Install OpenSKY.command` + its program |

The native build is a new app beside beta 2's. Saves and settings are shared: your beta-2 saves
load in it. Once it runs well for you, you can delete the beta-2 app in VitaShell (*not*
`ux0:data/opensky_saves`).

## What's new since beta 2

**Performance**
- The native build: OpenSKY draws with its own calls to the Vita's GPU (no vitaGL). In cities at
  544x352 it runs about twice as fast as beta 2.
- The world's creatures, followers and people run on the second core.
- Lighting per corner and a **Performance / Quality** setting. Batches are drawn in vertex-cache order.
- Fixed: a crash in fast travel when video memory ran out.

**The world**
- Skyrim's own distant detail (buildings, rocks, trees past the loaded area) and its mountains on
  the horizon.
- Full trees with their leaves, grass, chimney smoke, the sun's glare with soft rays, and sharper
  textures near you.
- Carriages to every hold's capital. Roadside plants can be picked.
- Fixed: invisible walls (e.g. a fort's gate), houses that looked on fire, NPCs sitting on ore
  veins, and waking in the sky after jail.

**Magic**
- Skyrim's own spell effects from your files: hands, bolts, bursts, hit art, cloaks, wards, and
  the summons' portal.
- Dual casting, wards that break, and enemy mages with their own spells (streams included).
- Enchanted weapons glow in their effect's colour.
- No more stutter the first time each spell is readied.

**Combat**
- Killmoves are back, as Skyrim's (**Options > Gameplay** to turn them off). Bodies fall as
  ragdolls.
- Followers fight as Skyrim's do, and don't walk into or through enemies.
- Dragons land, breathe and bite at whoever they're fighting, not only you.
- The sneak bonus now applies only while unseen.

**Menus and presentation**
- Menus redone in Skyrim's own lettering: options in tabs, the inventory with its turning item,
  the pause menu's still of you, and barter and containers in the same style.
- Skyrim's title page and loading screens, from your files.
- Fixed: O from a submenu (e.g. the inventory) now goes back to the pause menu, rather than the
  next O closing the menu.

## Known issues

- Performance at 960x544 is still being worked on; 544x352 or 720x448 play best.
- Many side quests don't exist yet.
- The DLC lands (Solstheim, Soul Cairn, Forgotten Vale) aren't in this beta.

Please send `ux0:data/opensky_log.txt` with any report.
