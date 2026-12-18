# qhd_id1: Quake 1.06 game code with projectiles from the gun barrel

Quake's original game code (v1.06, GPL, via https://github.com/maddes-b/QuakeC-releases) with one change:
rockets, grenades and nails leave from the barrel of the view weapon instead of a fixed point near the eye, and
still fly to where the crosshair (or autoaim) points.

The engine sends `cl_gunx`, `cl_guny` and `cl_gunz` to the server as userinfo (FTE experimental, 17 Dec 2026 on),
and `W_Muzzle` in `weapons.qc` adds them to each gun's barrel position, so the projectiles follow the gun wherever
those are set. If something is between your eye and the barrel (a wall, or a monster at point blank), it fires
from the eye so you can't shoot through it.

Build: `fteqcc -srcfile progs.src` here gives `progs.dat`. Zip it into a pk3 (e.g. `qhd_progs.pk3`) and put that
in `id1`; a pk3 takes priority over the original `pak0.pak`.

Not covered: `r_viewmodel_fov` draws the gun with its own field of view, so when it's set the gun appears somewhere
other than where it really is and nothing can line up. View bob also moves the gun slightly.
