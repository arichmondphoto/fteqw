#!/bin/sh
# Wraps an FTE SDL2 build into a self-contained FTE-Forked.app bundle.
#
# usage: dist/macos/make_app.sh <engine binary> <output dir> [version]
#   eg:  dist/macos/make_app.sh engine/release/fteqw-glsdl2 engine/release 1.06
#
# optional: MOLTENVK_LIB=/path/to/libMoltenVK.dylib, see below.
# optional: APP_NAME, BUNDLE_ID and APP_ICON (an .icns in this folder, without the extension) make a differently named app,
# eg: the dev build: APP_NAME="FTE-Forked Dev" BUNDLE_ID=io.github.arichmondphoto.fte-forked.dev APP_ICON=FTE-Forked-Dev.
# optional: EXTRA_BIN=/path/to/tool copies another program into Contents/MacOS (signed with the rest), eg: fte-mcp for the dev build.
# optional: SDL2_LIB=/path/to/SDL2.framework/Versions/A/SDL2 bundles that SDL2 instead of the one the binary
# was linked against. homebrew's 'sdl2' is now sdl2-compat, a shim that dlopens homebrew's SDL3 at runtime
# (which dylibbundler can't see) and is built for the build machine's macOS version, so release builds
# should use the official SDL2 framework from libsdl.org instead.
#
# needs: dylibbundler (brew install dylibbundler) plus the Xcode command line tools (otool, codesign).
# Non-system dylibs the binary links against (homebrew's SDL2, etc) get copied into
# Contents/Frameworks and the binary is pointed at them, so the app runs without homebrew.
# Everything is ad-hoc signed, which Apple Silicon requires for any code to run.
set -e

BIN="$1"
OUT="$2"
VER="${3:-0}"
if [ -z "$BIN" ] || [ -z "$OUT" ] || [ ! -f "$BIN" ]; then
	echo "usage: $0 <engine binary> <output dir> [version]" >&2
	exit 1
fi

HERE="$(cd "$(dirname "$0")" && pwd)"
APP_NAME="${APP_NAME:-FTE-Forked}"
BUNDLE_ID="${BUNDLE_ID:-io.github.arichmondphoto.fte-forked}"
APP_ICON="${APP_ICON:-FTE-Forked}"
APP="$OUT/$APP_NAME.app"
EXE="$APP/Contents/MacOS/fte-forked"	#matches CFBundleExecutable
FW="$APP/Contents/Frameworks"

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources" "$FW"

cp "$BIN" "$EXE"
chmod 755 "$EXE"
cp "$HERE/$APP_ICON.icns" "$APP/Contents/Resources/$APP_ICON.icns"
if [ -n "$EXTRA_BIN" ]; then
	cp "$EXTRA_BIN" "$APP/Contents/MacOS/"
	chmod 755 "$APP/Contents/MacOS/$(basename "$EXTRA_BIN")"
fi
# default settings, in id1 where the engine reads and saves its config.
mkdir -p "$APP/Contents/Resources/id1"
cp "$HERE/fte.cfg" "$APP/Contents/Resources/id1/fte.cfg"
chmod 644 "$APP/Contents/Resources/id1/fte.cfg"
# QuakeWorld gamecode (built from the GPL Quake source release), for hosting QuakeWorld-rules games (fte.cfg itself uses progs.dat).
cp "$HERE/qwprogs.dat" "$APP/Contents/Resources/id1/qwprogs.dat"
chmod 644 "$APP/Contents/Resources/id1/qwprogs.dat"
printf 'APPL????' > "$APP/Contents/PkgInfo"
cat > "$APP/Contents/Resources/id1/copy_pak0_and_pak1_here.txt" <<'EOF'
Copy pak0.pak and pak1.pak from the id1 folder of your Quake install (Steam, GOG or CD)
into this folder. Copy the files themselves rather than the whole id1 folder: replacing
this folder would delete the settings and game files that come with the app.

The file names must be lower case: pak0.pak and pak1.pak.
EOF
cat > "$APP/Contents/Resources/README.txt" <<'EOF'
FTE-Forked.app keeps its game data inside the app:
  1. Move FTE-Forked.app to your Applications folder.
  2. Clear the download quarantine (the app isn't notarised), in Terminal:
         xattr -dr com.apple.quarantine /Applications/FTE-Forked.app
  3. Right-click FTE-Forked.app, choose Show Package Contents, open Contents/Resources/id1,
     and copy pak0.pak and pak1.pak from your Quake install's id1 folder into it.
     Copy the files, not the whole id1 folder: replacing the app's id1 folder would
     delete the settings and game files that come with it. (If you open the app
     without the pak files, it opens Contents/Resources for you.)

Do step 2 before step 3: macOS checks a downloaded app's contents on first launch,
and would treat one with extra files in it as damaged.

Settings and saves are stored in the app's id1 folder. When you replace the app with a
newer build, copy them across along with the pak files (if Contents/Resources isn't
writable, eg: on a standard user account, they go in ~/Library/Application Support/fte).

To use game data from somewhere else instead:
    open /Applications/FTE-Forked.app --args -basedir "/path/to/quake"
EOF

# copy in homebrew (or other non-system) libraries and rewrite the load paths to point inside the bundle.
dylibbundler -cd -of -b -x "$EXE" -d "$FW/" -p @executable_path/../Frameworks/

SDLDST="$FW/libSDL2-2.0.0.dylib"
if [ -n "$SDL2_LIB" ] && [ -e "$SDLDST" ]; then
	# swap in the requested SDL2 (thinned to the binary's architecture), keeping the name the binary now expects.
	rm -f "$SDLDST"
	ARCH="$(lipo -archs "$EXE" | awk '{print $1}')"
	if lipo -archs "$SDL2_LIB" | grep -qw "$ARCH" && [ "$(lipo -archs "$SDL2_LIB" | wc -w)" -gt 1 ]; then
		lipo "$SDL2_LIB" -thin "$ARCH" -output "$SDLDST"
	else
		cp "$SDL2_LIB" "$SDLDST"
	fi
	chmod 755 "$SDLDST"
	install_name_tool -id @executable_path/../Frameworks/libSDL2-2.0.0.dylib "$SDLDST"
	echo "bundled SDL2 from $SDL2_LIB"
elif [ -e "$SDLDST" ] && otool -l "$SDLDST" | grep -q 'sdl3'; then
	echo "error: the bundled SDL2 is homebrew's sdl2-compat, which needs SDL3 at runtime. set SDL2_LIB to a real SDL2." >&2
	exit 1
fi

# optional: MOLTENVK_LIB=/path/to/libMoltenVK.dylib bundles MoltenVK (vulkan on metal) for builds with the vulkan renderer.
# the engine points SDL at Contents/Frameworks/libMoltenVK.dylib itself.
if [ -n "$MOLTENVK_LIB" ]; then
	MVKDST="$FW/libMoltenVK.dylib"
	ARCH="$(lipo -archs "$EXE" | awk '{print $1}')"
	if [ "$(lipo -archs "$MOLTENVK_LIB" | wc -w)" -gt 1 ] && lipo -archs "$MOLTENVK_LIB" | grep -qw "$ARCH"; then
		lipo "$MOLTENVK_LIB" -thin "$ARCH" -output "$MVKDST"
	else
		cp "$MOLTENVK_LIB" "$MVKDST"
	fi
	chmod 755 "$MVKDST"
	install_name_tool -id @executable_path/../Frameworks/libMoltenVK.dylib "$MVKDST"
	echo "bundled MoltenVK from $MOLTENVK_LIB"
fi

# the minimum macOS version is whatever the newest piece needs (homebrew bottles target the os they were built on).
minos() {
	otool -l "$1" | awk '/LC_BUILD_VERSION/{f=1} f&&$1=="minos"{print $2; exit} /LC_VERSION_MIN_MACOSX/{g=1} g&&$1=="version"{print $2; exit}'
}
MINOS="$(minos "$EXE")"
for lib in "$FW"/*.dylib; do
	[ -e "$lib" ] || continue
	v="$(minos "$lib")"
	[ -n "$v" ] && MINOS="$(printf '%s\n%s\n' "$MINOS" "$v" | sort -t. -k1,1n -k2,2n -k3,3n | tail -n1)"
done
[ -n "$MINOS" ] || MINOS=11.0

sed -e "s/@VERSION@/$VER/g" -e "s/@MINOS@/$MINOS/g" -e "s/@APPNAME@/$APP_NAME/g" -e "s/@BUNDLEID@/$BUNDLE_ID/g" -e "s/@ICON@/$APP_ICON/g" "$HERE/Info.plist" > "$APP/Contents/Info.plist"
plutil -lint "$APP/Contents/Info.plist"

# make sure nothing still points outside the bundle.
if otool -L "$EXE" "$FW"/*.dylib 2>/dev/null | grep -E '^[[:space:]]+(/opt/homebrew|/usr/local)/' ; then
	echo "error: some libraries still reference paths outside the bundle (listed above)" >&2
	exit 1
fi

# sign inside-out. install_name_tool invalidates signatures, and unsigned code won't run on arm64.
for lib in "$FW"/*.dylib; do
	[ -e "$lib" ] || continue
	codesign --force --sign - "$lib"
done
if [ -n "$EXTRA_BIN" ]; then
	codesign --force --sign - "$APP/Contents/MacOS/$(basename "$EXTRA_BIN")"
fi
codesign --force --sign - "$EXE"
codesign --force --sign - "$APP"
codesign --verify --strict --verbose=2 "$APP"

echo "built $APP (macOS $MINOS+)"
otool -L "$EXE"
