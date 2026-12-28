# fte-mcp: driving FTE-Forked Dev from Claude

`fte-mcp` is an MCP server that lets an MCP client, such as the Claude desktop app, control a running copy of **FTE-Forked Dev**. It can run console commands, read and set cvars, load maps, move the player, wait for frames and take screenshots.

It's a development tool only. Its counterpart in the engine is a developer console that listens on `127.0.0.1` (this computer only, never the network). That console is compiled in only when the engine is built with `-DFTE_DEVCONSOLE`, which only the **FTE-Forked Dev** build uses. Normal builds and releases don't contain it.

## Setting up the dev app (macOS)

1. From the repository's Actions page, open the latest run on `experimental` and download **fteqw-macos-arm64-moltenvk-dev-…**. Unzip it, then unzip `fteqw-macos-arm64-moltenvk-dev.app.zip` inside.
2. Move **FTE-Forked Dev.app** to Applications, then clear the download quarantine in Terminal:

       xattr -dr "com.apple.quarantine" "/Applications/FTE-Forked Dev.app"

3. Give it its own game data. Right-click the app, choose Show Package Contents, and copy `pak0.pak`, `pak1.pak` and any QHD pk3s into `Contents/Resources/id1`. It has its own bundle ID, settings and saves, so it never touches your normal FTE-Forked.app.
4. Start it once and load a map. The console shows:

       devcon: developer console listening on 127.0.0.1:27999

## Setting up the dev build (Linux)

It's built for AMD Zen 4 processors, such as the Ryzen 7 7840HS.

1. From the repository's Actions page, open the latest **main** run on `experimental` and download **fteqw-linux64-znver4-dev-…**. Unzip it, then unpack `fte-forked-dev-linux64.tar.gz` where you want to keep it:

       tar -xzf fte-forked-dev-linux64.tar.gz -C ~/Games

2. Run its setup script, with the path of your Quake folder (the one that has `id1` in it):

       ~/Games/FTE-Forked-Dev/dev-setup.sh /path/to/your/quake

   It links your game files into the dev build's own `id1`, and adds `fte-mcp` to the Claude desktop app. It doesn't change anything in your Quake folder, and settings and saves stay in `FTE-Forked-Dev`.
3. Quit the Claude desktop app completely and open it again, then start `fte-forked-dev64`.

For a newer build, unpack it over the old one. There's no need to run the script again.

## Connecting the Claude desktop app

On Linux, `dev-setup.sh` does this for you. On a Mac, add `fte-mcp` to the Claude desktop app's MCP servers. The config file is `~/Library/Application Support/Claude/claude_desktop_config.json`:

```json
{
  "mcpServers": {
    "fte-dev": {
      "command": "/Applications/FTE-Forked Dev.app/Contents/MacOS/fte-mcp"
    }
  }
}
```

If the file already has an `mcpServers` section, add the `fte-dev` entry to it. Then quit and reopen the Claude desktop app.

The game has to be running for the tools to work. `fte-mcp` connects when a tool is used, and reconnects if the game was restarted.

## Tools

| Tool | What it does |
|---|---|
| `console` | Runs console commands (separate several with `;`), waits until they've finished, `wait`s included, and returns their output. |
| `cvar` | Reads a cvar, or sets it and reads it back. |
| `info` | Folders, loaded map, connection state, renderer, view position and angles, frame time. |
| `load_map` | Loads a map and waits until it's loaded and drawing. |
| `setpos` | Moves the player. With `is_view_position`, takes an eye position (such as `r_fog_lit_debug 3` prints) and subtracts the 22-unit eye height. |
| `wait_frames` | Waits for a number of frames, eg: to let smoothing settle. |
| `screenshot` | Returns a screenshot as an image, shrunk to `max_width` (default 1280). That uses `sips` on a Mac, and `ffmpeg` or ImageMagick on Linux if either's installed. The file is deleted afterwards unless `keep` is set. |

## Details

- **Port:** the console listens on `devcon_port` (default 27999; 0 turns it off). Start `fte-mcp --port N` to match a different one.
- **Protocol:** one request per line, `<id> <verb> <args>`, where the verb is `run`, `frames` or `info`. Each reply is `<id> <ok|err> <length>` on one line, followed by that many bytes. See `engine/client/cl_devconsole.c`.
- **Building `fte-mcp` by hand:** `cc -O2 -o fte-mcp tools/fte-mcp/fte-mcp.c`. It has no dependencies.
