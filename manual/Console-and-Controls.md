# Console and controls

## Default keys

| Key | Does |
|---|---|
| W A S D | Move |
| Mouse 1 | Fire |
| Mouse 2 or Space | Jump |
| E / C | Swim up / down |
| 1 to 8, mouse wheel | Choose a weapon |
| Shift | Hold to switch between walking and running |
| Tab | Scores |
| Y / T | Chat to everyone / your team |
| V | Voice chat |
| F6 / F9 | Quick save / quick load |
| F12 | Screenshot |
| ` | Open the console |

Change them in **Options > Controls**, or in the console: `bind f "impulse 7"`.

## Using the console

| Type | To |
|---|---|
| `fov` | See a setting's value and what it does |
| `fov 100` | Change it |
| `seta fov 100` | Change it and make sure it's saved |
| `cvarreset fov` | Put it back to its default |
| `apropos bloom` | Search every setting and command |
| `map dm3` | Start a map |
| `condump log.txt` | Save the console's text to a file in the `fte` folder |

Press Tab to complete a name. Some settings only change after `vid_restart`.

## Saving

Settings save by themselves. That's **Options > Auto-save Settings**, or `cfg_save_auto`. To save now, type `cfg_save`.

Commands in `id1/autoexec.cfg` run every time the game starts, after your saved settings. See [Config files](Config-Files).
