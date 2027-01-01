FTE-Forked @VERSION@ for macOS (Apple Silicon, macOS 12 or later)

FTE-Forked.app has three renderers: Metal (the default), Vulkan running on Metal through the bundled MoltenVK,
and OpenGL. Change it in Options > Video Options > Renderer.

Installing:
1. Move FTE-Forked.app to your Applications folder.
2. The app isn't notarised, so clear the download quarantine first (in Terminal):
     xattr -dr com.apple.quarantine /Applications/FTE-Forked.app
3. Copy pak0.pak and pak1.pak from your Quake install's id1 folder into
   FTE-Forked.app/Contents/Resources/id1 (right-click the app > Show Package Contents).
   Copy the files, not the whole id1 folder, which would delete any settings in it.
   Opening the app without the pak files opens Contents/Resources for you.

Updating:
Everything is kept inside the app, in Contents/Resources: settings, pak files and packs in the id1 folder,
saved games and screenshots in the fte folder. Before you replace the app with a newer release, copy both
folders out of the old one. Do steps 1 and 2 with the new app, then copy their contents back in.

Options > Graphics Presets has ready-made looks. The QHD preset is for use with the QHD packages only,
so install those from the Updates menu first.

On a screen with HDR turned on, choose it in Options > Video Options > HDR. It needs Metal or Vulkan, and is off until you do.

The Updates menu offers the QHD high-definition packs: https://github.com/arichmondphoto/qhd/releases
