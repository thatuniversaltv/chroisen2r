# the mod loader

this runs the mods in `mods/builtin/` on the port. [docs/modding.md](../../docs/modding.md) shows how to write one.

- `port-mods.c`: finds mods, reads `mod.txt`, keeps `mods.dat`, and has the lists of ids it knows (`NATIVES`, `supported`, `scriptMods`)
- `lua-mods.c`: runs `main.lua`
- `hooks.c`, `game*.c`: the moments where the port asks mods, and the things mods may do to the game
- `draw-*.c`, `menu-*.c`: hooks for the camera, minimap, death menu and settings
- `bulk-fuse.c` runs the stone exchanges and bag fusions. `crafter.inc` skips empty slots in the rebirth shop
- `input-*.c`: keyboard, controller and button hints
- `replays/`: scripted runs for single mods

a switched-off C mod still registers its handlers. the port skips those handlers and skips loading switched-off Lua scripts. `--no-mods` skips the whole loader.
