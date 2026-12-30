# mods

optional changes to the game. bulk fusion starts on. controller support, keyboard shortcuts and button hints start on for PC. use SYSTEM > Mods and restart the game.

- `api/`: what a mod may do. `chroisen2r_mod.h` is the one to read first
- `builtin/`: the 22 mods in this repo. 21 work. `online_services` is a placeholder the port doesn't build
- `examples/`: try [half price](examples/half_price_chro/), [a slider](examples/price_cap/) or [a map log](examples/map_log/) in Lua, or [a map notice](examples/map_notice/) in C

[docs/modding.md](../docs/modding.md) shows how to write one. `pnpm mods:check` checks the packages.

| mod                                                                | what it does                                             |
| ------------------------------------------------------------------ | -------------------------------------------------------- |
| [adaptive_controls](builtin/adaptive_controls/README.md)           | button hints and a skill row for keyboard and controller |
| [auto_pickup](builtin/auto_pickup/README.md)                       | picks up drops near you                                  |
| [autosave](builtin/autosave/README.md)                             | saves for you                                            |
| [big_minimap](builtin/big_minimap/README.md)                       | bigger dungeon map in the corner                         |
| [bulk_fuse](builtin/bulk_fuse/README.md)                           | exchange stones or fuse pairs in batches                 |
| [bulk_sell](builtin/bulk_sell/README.md)                           | sell many items at once                                  |
| [camera_zoom](builtin/camera_zoom/README.md)                       | zoom in and out                                          |
| [chro_monster_drops](builtin/chro_monster_drops/README.md)         | monsters sometimes drop Chro                             |
| [chro_purchase_limits](builtin/chro_purchase_limits/README.md)     | limits on some Chro shop items, per save                 |
| [controller_support](builtin/controller_support/README.md)         | play with a controller                                   |
| [free_chro_shop](builtin/free_chro_shop/README.md)                 | everything in the Chro shop is free                      |
| [game_speed](builtin/game_speed/README.md)                         | up to twice as fast                                      |
| [instant_strengthening](builtin/instant_strengthening/README.md)   | skips the strengthening animation                        |
| [keyboard_shortcuts](builtin/keyboard_shortcuts/README.md)         | keys for skills, menus and the map                       |
| [online_services](builtin/online_services/README.md)               | online saves; not part of the port yet                   |
| [per_save_storage](builtin/per_save_storage/README.md)             | storage for each save instead of a shared one            |
| [quest_chro_rewards](builtin/quest_chro_rewards/README.md)         | quests pay Chro                                          |
| [quest_recovery](builtin/quest_recovery/README.md)                 | replaces a lost quest item                               |
| [quick_hotbar](builtin/quick_hotbar/README.md)                     | switches the hotbar page at once                         |
| [streamlined_death_menu](builtin/streamlined_death_menu/README.md) | hides the Recovery Book row when you have none           |
| [turbo_attack](builtin/turbo_attack/README.md)                     | hold to keep attacking                                   |
| [upscaling](builtin/upscaling/README.md)                           | sharper or smoother picture on big screens               |
