# QHD packs and Updates

[QHD](https://github.com/arichmondphoto/qhd) is a set of faithful high-definition packs for the original Quake. The game downloads them for you.

## Installing

1. Choose **Options > Updates and Packages**.
2. The first time, choose **Okay** to look for updates, then **Enable** for the QHD packs.
3. Open the **QHD** and **Community** groups and select the packs you want. Selecting again unmarks a pack.
4. Choose **Apply**, check the list and confirm. The textures (about 410 MB) and normal maps (about 760 MB) take a while.
5. Turn on the look with **Options > Graphics Presets > QHD (for QHD Packs)**.

You can also download the `.pk3` files from [QHD's releases](https://github.com/arichmondphoto/qhd/releases) and put them in `id1` yourself. Use one way or the other for each pack, or it may be listed twice.

## The packs

| Pack | What it adds | QHD preset |
|---|---|---|
| QHD Textures | Remade map textures | Needed |
| QHD Normal Maps | Surface detail and shine for those textures | Needed |
| QHD Model Skins | Skins for the player, monsters, weapons and items | Needed |
| QHD Particles | The Modern FPS explosions, smoke, blood and marks | Needed |
| QHD Entities | Fog for the original maps, based on the 25th-anniversary remaster | Needed |
| Vispatches | Lets you see through water on the original maps | Recommended |
| QRP HUD and menus | Sharp HUD, menu and console graphics | Optional |
| Quake Sound Bulb | Higher-quality versions of the original sounds | Optional |
| Deathmatch maps | Five classic community maps, with high-definition textures | Optional |

## Mission packs

There are QHD packs for three mission packs. Each needs the mission pack's own pak files, in a folder next to `id1`.

| Pack | Mission pack | Folder | Size |
|---|---|---|---|
| QHD Scourge of Armagon | Mission Pack 1 | `hipnotic` | 403 MB |
| QHD Dissolution of Eternity | Mission Pack 2 | `rogue` | 646 MB |
| QHD Dimension of the Past | Episode 5 | `dopa` | 155 MB |

Install the textures, normal maps and model skins above as well, because the mission packs use those too. The first two packs come with their own status bar graphics.

To play one, choose it from **Mods** in the main menu. If it doesn't have the QHD look, choose the **QHD** preset again there, because some [keep their own settings](Config-Files#mods).

If you install these by hand, `qhd_hipnotic_hud.pk3` goes in `hipnotic` and `qhd_rogue_hud.pk3` in `rogue`. Everything else goes in `id1`.

## Other mods

A mod with its own maps shows either all high-definition textures or all of its originals, never a mix. Until there's an HD pack for it, it uses the originals. *Dimension of the Machine* is one of these.

- The HD status bar stays on, unless the mod has its own.
- High-resolution files that come with the mod still work.
- Mods played on Quake's own maps, such as deathmatch mods, keep the QHD textures.
- Many mods [keep their own settings](Config-Files#mods), so you may need to choose the **QHD** preset and your other settings again in each one.

If you make an HD pack for a mod, end its file name with the mod's folder name, such as `mypack_mymod.pk3`, or put the pictures in the mod's own `textures` folder.

## Updating and removing

- **Update:** choose **Mark Updates**, then **Apply**.
- **Check automatically:** set **Auto Update** to **Stable Updates**. The game then looks for newer versions of your installed packs each time it starts, and asks before changing anything. It's off by default.
- **Remove:** select the installed pack so it's marked for removal, then **Apply**.
