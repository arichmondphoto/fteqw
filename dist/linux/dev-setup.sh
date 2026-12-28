#!/bin/sh
# Sets up FTE-Forked Dev: links your game files into its own id1 folder, and adds fte-mcp to the Claude desktop app.
#   ./dev-setup.sh /path/to/your/quake       (the folder that has id1 in it)
# Nothing in that folder is changed. Settings and saves stay in this folder.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
GAME="$1"
if [ -z "$GAME" ] || [ ! -d "$GAME/id1" ]; then
	echo "usage: $0 /path/to/your/quake    (the folder that has id1 in it)"
	exit 1
fi
GAME="$(cd "$GAME" && pwd)"
[ "$GAME" != "$HERE" ] || { echo "that's this folder. give it the one your game files are in."; exit 1; }

# id1, and the mission packs if they're there.
for dir in id1 hipnotic rogue dopa mg1; do
	[ -d "$GAME/$dir" ] || continue
	mkdir -p "$HERE/$dir"
	for f in "$GAME/$dir"/*.[pP][aA][kK] "$GAME/$dir"/*.[pP][kK]3; do
		[ -f "$f" ] && ln -sfn "$f" "$HERE/$dir/"
	done
	echo "$dir: $(find "$HERE/$dir" -maxdepth 1 -type l | wc -l) files linked"
done

CONFIG="${XDG_CONFIG_HOME:-$HOME/.config}/Claude/claude_desktop_config.json"
if command -v python3 >/dev/null 2>&1; then
	python3 - "$CONFIG" "$HERE/fte-mcp" <<'PY'
import json, os, shutil, sys
path, mcp = sys.argv[1:]
config = {}
if os.path.exists(path) and os.path.getsize(path):
    with open(path) as f:
        config = json.load(f)	# (stops here, changing nothing, if it isn't valid)
    shutil.copy2(path, path + ".before-fte-dev")
os.makedirs(os.path.dirname(path), exist_ok=True)
config.setdefault("mcpServers", {})["fte-dev"] = {"command": mcp}
with open(path + ".new", "w") as f:
    json.dump(config, f, indent=2)
os.replace(path + ".new", path)
print("added fte-dev to", path)
PY
else
	echo "python3 isn't installed, so add this to $CONFIG yourself:"
	echo "{ \"mcpServers\": { \"fte-dev\": { \"command\": \"$HERE/fte-mcp\" } } }"
fi
echo
echo "Now quit the Claude desktop app completely, open it again, and start $HERE/fte-forked-dev64"
