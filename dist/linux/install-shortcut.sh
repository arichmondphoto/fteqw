#!/bin/sh
# Adds FTE-Forked to your desktop's application menu, pointing at this folder.
# Run it from the folder that holds fte-forked64 and id1 (or anywhere: it finds its own folder).
# Run it again if you move the folder. Nothing outside your home folder is touched.
set -e

DIR="$(cd "$(dirname "$0")" && pwd)"
BIN="$DIR/fte-forked64"
APPS="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
ICONS="${XDG_DATA_HOME:-$HOME/.local/share}/icons/hicolor/96x96/apps"

if [ ! -f "$BIN" ]; then
	echo "fte-forked64 isn't next to this script ($DIR)." >&2
	exit 1
fi
chmod +x "$BIN"
if [ ! -f "$DIR/id1/pak0.pak" ]; then
	echo "Note: $DIR/id1/pak0.pak is missing. Copy pak0.pak and pak1.pak from your Quake id1 folder before playing."
fi

mkdir -p "$APPS" "$ICONS"
if [ -f "$DIR/fte-forked.png" ]; then
	cp "$DIR/fte-forked.png" "$ICONS/fte-forked.png"
fi

# Exec and Path are quoted so a folder with spaces in its name still works. Path makes the game start in
# this folder, which is how it finds id1.
cat > "$APPS/fte-forked.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=FTE-Forked
GenericName=Quake engine
Comment=Play Quake with FTE-Forked
Exec="$BIN"
Path=$DIR
Icon=fte-forked
Terminal=false
Categories=Game;ActionGame;
EOF
chmod +x "$APPS/fte-forked.desktop"

command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$APPS" >/dev/null 2>&1 || true
command -v gtk-update-icon-cache >/dev/null 2>&1 && gtk-update-icon-cache -q -t "${XDG_DATA_HOME:-$HOME/.local/share}/icons/hicolor" >/dev/null 2>&1 || true

echo "Added FTE-Forked to your application menu (it may take a moment, or a log out and back in, to appear)."
echo "To remove it: rm \"$APPS/fte-forked.desktop\" \"$ICONS/fte-forked.png\""
