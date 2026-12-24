# Playing online

FTE-Forked works with both **QuakeWorld** and **NetQuake** servers. None of this fork's changes affect that.

- **Find a game:** use **Multiplayer** in the main menu, or press F5.
- **Join by address:** `connect address:port`. `reconnect` joins again and `disconnect` leaves.
- **Set your name:** `name Ranger`.
- **Chat:** Y for everyone, T for your team.

The server browser hides full servers and NetQuake servers at first. To show NetQuake servers, use `sb_hidenetquake 0`.

## Hosting

```
deathmatch 1
maxclients 8
map dm3
```

`sv_progs` picks the game code and is best left blank: the game chooses for itself. If you add a `qwprogs.dat`, deathmatch uses QuakeWorld rules. To always use the original rules, set `sv_progs progs.dat`.

More: [Playing online settings](Settings-Online) and [Game and server settings](Settings-Server).
