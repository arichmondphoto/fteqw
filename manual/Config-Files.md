# Config files

Config files are plain text files of console commands, which you can open in any text editor. The game reads them each time it starts.

## The order they're read in

Each one can change what the ones before it set, so the last one wins.

| | File | What it is | Edit it? |
|---|---|---|---|
| 1 | Built-in defaults | FTE-Forked's own starting settings and keys. Not a file. | |
| 2 | `config.cfg` | Settings saved by **another Quake engine**, such as QuakeSpasm. The game reads it but never changes it. | Only to remove it |
| 3 | `fte.cfg` | **Your saved settings and keys.** The game rewrites it when it saves. | Better to use the menus or console |
| 4 | `autoexec.cfg` | **Your own commands**, which you write yourself. The game never changes it. | Yes |

They all go in `id1`, next to the pak files.

## config.cfg: left over from another engine

If you copied your whole `id1` folder from another Quake install, it may have a `config.cfg`. On the first start, its settings replace the game's defaults. The game might open in a window, walk instead of run, or have different keys and mouse speed.

To avoid that, do one of these:
- Delete or rename `config.cfg` before the first start.
- Choose a look in **Options > Graphics Presets**. The **QHD** preset sets nearly everything except your name, colors and keys.

Once you have an `fte.cfg`, it takes over, so an old `config.cfg` rarely matters. Keep it if you want your old keys.

## fte.cfg: your saved settings

- Changes you make in the menus are saved here by themselves. In the console, `seta` makes sure a setting is saved.
- Quit the game before editing it by hand, or the game may write over your changes.
- Lines starting with `//` are notes, and do nothing.
- Only one is read. If there's an `fte.cfg` in both `id1` and the `fte` folder, the one in `fte` is used.

## autoexec.cfg: your own commands

Make a text file with this name in `id1`, with one command on each line:

```
// a lower gun
cl_gunz -3
// a key for quick saves
bind F7 "save quick"
```

It runs last, so it beats both your saved settings and any preset, every time you start. If a setting keeps coming back after you change it, look here.

## Your own setups

- `cfg_save mysetup` saves all of your settings to `fte/configs/mysetup.cfg`.
- `cfg_load mysetup` loads them again.
- `exec myfile.cfg` runs any config file in your game folder.

## Mods

Most large mods keep their own settings. What you change while playing one is saved in the mod's own `fte.cfg`, separate from Quake's.

- **The first time you play a mod,** it usually starts with a copy of your Quake settings. One that brings its own `default.cfg`, such as *Scourge of Armagon*, starts with the default settings instead.
- **After that, the two are separate.** If you change something in Quake, such as choosing the **QHD** preset or a new mouse speed, and then switch to *Arcane Dimensions*, you need to change it there too. It's the same the other way round.
- **Some mods share Quake's settings.** If a mod has no config files of its own, such as *Dimension of the Machine* and *Dimension of the Past*, changes you make in it are saved for Quake as well.

To copy all of your settings and keys to a mod, use `cfg_save mysetup` in Quake, switch to the mod, then use `cfg_load mysetup`.

An `autoexec.cfg` in `id1` also runs in mods, unless the mod has its own. That makes it a good place for settings you want everywhere.

## Servers

A dedicated server runs `server.cfg` instead of the files above, if there is one. That's the place for its name, rules and password.

## Other files the game makes

| File | What it is |
|---|---|
| `installed.lst` | The packs you installed from Updates, and your Auto Update choice. Don't delete it. |
| `conhistory.txt` | What you've typed in the console |
| `listip.cfg` | Banned addresses, if you host games and use `writeip` |

## Starting fresh

Quit, then rename `fte.cfg` (in `id1`, and in `fte` if there's one there) and any `config.cfg`. The next start uses the built-in defaults. Your saved games and packs aren't affected.
