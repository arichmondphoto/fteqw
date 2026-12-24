FTE-Forked @VERSION@ for macOS (Apple Silicon, macOS 11 or later)

FTE-Forked.app has both renderers: OpenGL, and Vulkan running on Metal through the bundled MoltenVK.

Installing:
1. Move FTE-Forked.app to your Applications folder.
2. The app isn't notarised, so clear the download quarantine first (in Terminal):
     xattr -dr com.apple.quarantine /Applications/FTE-Forked.app
3. Copy pak0.pak and pak1.pak from your Quake install's id1 folder into
   FTE-Forked.app/Contents/Resources/id1 (right-click the app > Show Package Contents).
   Copy the files, not the whole id1 folder, which would delete the game files that come with the app.
   Opening the app without the pak files opens Contents/Resources for you.

Settings and saves are kept in the app's id1 folder, so copy them across along with the pak files
when you replace the app with a newer release.

Options > Graphics Presets has ready-made looks. The QHD preset is for use with the QHD packages only,
so install those from the Updates menu first.

The Updates menu offers the QHD high-definition packs: https://github.com/arichmondphoto/qhd/releases
