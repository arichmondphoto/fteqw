# Installing

You need `pak0.pak` and `pak1.pak` from the `id1` folder of your own copy of Quake (Steam, GOG or CD). File names must be lower case.

Download the game from [Releases](https://github.com/arichmondphoto/fteqw/releases).

## macOS (Apple Silicon, macOS 12 or later)

Do these in order. An app that's changed before it's allowed is reported as damaged.

1. Move `FTE-Forked.app` to your Applications folder.
2. Allow the app, because it isn't notarised. In Terminal:
   ```
   xattr -dr com.apple.quarantine /Applications/FTE-Forked.app
   ```
3. Right-click the app and choose **Show Package Contents**. Copy the two pak files into `Contents/Resources/id1`. Copy the files, not the whole folder.

## Linux (64-bit)

1. Unzip everything into its own folder, such as `~/Games/Quake`.
2. Copy the two pak files into its `id1` folder.
3. Run `./fte-forked64`, or `sh install-shortcut.sh` to add it to your application menu.

## Windows (64-bit)

1. Unzip everything into its own folder, such as `C:\Games\Quake`.
2. Copy the two pak files into its `id1` folder.
3. Run `fte-forked64.exe`. If Windows warns about an unknown publisher, choose **More info**, then **Run anyway**.

## Screen size

macOS starts at your desktop's size. Linux and Windows start at 1920x1080; change it in **Options > Video Options**, then choose **Apply Settings**.

## Where your files are

| What | Where |
|---|---|
| Settings | `id1/fte.cfg` (or `fte/fte.cfg`, if there's already one there) |
| Your own extra settings | `id1/autoexec.cfg` (you make this; it runs at every start). See [Config files](Config-Files). |
| Packs from Updates | `id1` |
| Saved games, screenshots and console logs | the `fte` folder, next to `id1` |

On a Mac, both folders are inside the app, in `Contents/Resources`. If the game's folder can't be written to, these go here instead:
- **macOS:** `~/Library/Application Support/fte`
- **Linux:** `~/.local/share/fte`
- **Windows:** your Saved Games folder

On a Mac or Linux, if that folder already exists, the game uses it even when its own folder can be written to.

## Updating the game

- **Linux and Windows:** unzip the new release over the old one.
- **macOS:** the new app replaces the old one *and everything inside it*. Copy the `id1` and `fte` folders out first. Allow the new app (step 2), then copy your files back in. If you skip the `fte` folder, you lose your saved games.
