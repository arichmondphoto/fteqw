#!/bin/sh
# Wraps an FTE SDL2 build into a self-contained FTEQW.app bundle.
#
# usage: dist/macos/make_app.sh <engine binary> <output dir> [version]
#   eg:  dist/macos/make_app.sh engine/release/fteqw-glsdl2 engine/release 1.06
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
APP="$OUT/FTEQW.app"
EXE="$APP/Contents/MacOS/fteqw"
FW="$APP/Contents/Frameworks"

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources" "$FW"

cp "$BIN" "$EXE"
chmod 755 "$EXE"
cp "$HERE/FTEQW.icns" "$APP/Contents/Resources/FTEQW.icns"
printf 'APPL????' > "$APP/Contents/PkgInfo"
cat > "$APP/Contents/Resources/README.txt" <<'EOF'
Put FTEQW.app in your Quake folder, next to the id1 folder (the one containing pak0.pak),
and double-click it.

To use game data somewhere else, run for example:
    open FTEQW.app --args -basedir "/path/to/quake"

Settings and saves go in the game folder, or in ~/.local/share/fte if the game folder isn't writable.
EOF

# copy in homebrew (or other non-system) libraries and rewrite the load paths to point inside the bundle.
dylibbundler -cd -of -b -x "$EXE" -d "$FW/" -p @executable_path/../Frameworks/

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

sed -e "s/@VERSION@/$VER/g" -e "s/@MINOS@/$MINOS/g" "$HERE/Info.plist" > "$APP/Contents/Info.plist"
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
codesign --force --sign - "$EXE"
codesign --force --sign - "$APP"
codesign --verify --strict --verbose=2 "$APP"

echo "built $APP (macOS $MINOS+)"
otool -L "$EXE"
