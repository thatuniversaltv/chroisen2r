<img src="docs/art/banner.svg" width="100%" alt="chroisen2r: a night sky over hills, and a small traveller in front of an old phone that stands there like a ruin">

<p align="center"><sub>that sky has 1,432 stars. one for every function in the game.</sub></p>

The Chronicles of Chroisen 2 is an old Korean action RPG for phones. it came out in Korea in 2012, made by Wine Mobile, and in English in 2014, from Kingkong Games. this repo has its game code as readable C, plus a port that runs that code on PC and Android today, with optional mods. you can also build it for the web. if you also have a Mac, it builds for the iOS simulator too.

compile the C with the compiler they used back then and you get the original library back, byte for byte. one command checks that on your own machine.

> [!IMPORTANT]
> **bring your own 1.0.6 APK.** there are no game files here: no APK, art, sound, text files or saves. the build reads your copy.

this is an unofficial fan project, not connected to or approved by the game's developers or publishers. it was built with a lot of AI help.

## who it's for

- **you want to play it.** [build the port](#try-it) and give it your APK. there's no ready-made download here, so you'll need a terminal once.
- **you want to know how the game works.** drops, damage, enemy AI, the shop: it's all in [`decomp/`](decomp/README.md).
- **you want to change it.** [make a mod](docs/make-a-mod.md). the smallest one is four lines.

## try it

you need Linux on x86-64, Node 24+, pnpm and a few packages. [docs/building.md](docs/building.md) lists them.

```sh
pnpm install
pnpm decomp:setup --apk /absolute/path/to/Chroisen2.apk
pnpm decomp:verify
pnpm port:build
pnpm port:run
```

`decomp:setup` downloads two old Android NDKs from Google (about 820 MB) and checks their SHA-256. `port:run` opens the launcher.

## what's in here, and what isn't

| in the repo                                           | not in the repo                                   |
| ----------------------------------------------------- | ------------------------------------------------- |
| source for all 1,432 functions of the game's library  | the APK, or anything unpacked from it             |
| the port: window, sound, input, launcher, menus       | the game's art, music, sound, maps and story text |
| 21 working mods, a mod API and four examples to copy  | ready-made builds or downloads                    |
| the tools that build it and check it against your APK | anyone's saves                                    |

one gray spot: some short texts and small number tables from the original library are inside the C, because the bytes can't match without them. a test of the bulk sell mod also lists which quest needs which item (71 rows of ids, no text).

and one thing you'll see as soon as you open a file: `#ifdef C2R_PORT`. the byte check compiles `decomp/` without that flag, the port compiles it with. 313 of the 764 source files there have such parts, 715 in all. about 680 only swap declarations and types, so the same code builds on a PC and for 64-bit. about 30 hand something to the port: a question for the mods, a Chro shop purchase that used to go to the server, a save to write. four change the code itself. [decomp/README.md](decomp/README.md#port-only-parts) says which.

## how the pieces fit

<p>
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/art/how-it-fits-dark.svg">
  <img src="docs/art/how-it-fits-light.svg" alt="decomp holds the game as C. compiled with the original compiler it gives the same library as the one in your APK. the port runs the same C, reads art and sound from your APK, asks mods through hooks, and runs on PC, Android, the web and the iOS simulator.">
</picture>
</p>

| folder         | what's in it                                                                                                                             |
| -------------- | ---------------------------------------------------------------------------------------------------------------------------------------- |
| `decomp/`      | the original game as C code, all 1,432 functions ([how it's laid out](decomp/README.md))                                                 |
| `port/`        | what makes it run on PC and Android: window, sound, input, launcher, menus, mod loader                                                   |
| `mods/`        | the mod API, the built-in mods and four examples ([mods/README.md](mods/README.md))                                                      |
| `tools/`       | the build and the byte check                                                                                                             |
| `docs/`        | guides: [building](docs/building.md), [the byte check](docs/decomp.md), [your first mod](docs/make-a-mod.md), [modding](docs/modding.md) |
| `third_party/` | Lua, and the license text of every outside library                                                                                       |

## how the byte check works

you don't have to trust us that the C is faithful. take this function, the whole of [`use-mana.c`](decomp/module-27/use-mana.c):

```c
void UseMana(int cost) {
    if (Xion.words[5] > cost)
        Xion.words[5] = Xion.words[5] - cost;
    else
        Xion.words[5] = 0;
}
```

it compiles to 32 bytes, and they're the same 32 bytes that sit in your APK. write `>=` instead of `>` and the game would play exactly the same, but one byte is different and the check says no.

`pnpm decomp:verify` does that for everything:

1. compile every file in `decomp/` with the compiler the original was built with (GCC 4.8 from the Android NDK).
2. compare each function with the one inside your APK: same size, same ARM/Thumb mode, same SHA-256.
3. link everything together and compare the whole file.

it should end with:

```text
bytes exact: 1432/1432 functions
byte-identical to the original: yes
PASS
```

## how far along it is

every box is one function, and bigger boxes are more bytes. all of them give the original bytes. the color says how nice the source is:

<p>
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/art/progress-dark.svg">
  <img src="docs/art/progress-light.svg" alt="map of all 1,432 functions sized by bytes: 1,368 in blue, 58 in green, 6 in orange">
</picture>
</p>

|     | functions | what they are                                                           |
| --- | --------: | ----------------------------------------------------------------------- |
| 🟦  |     1,368 | C that also passes our code rules: no fake code, no tricks              |
| 🟩  |        58 | assembly from libgcc, the compiler's own helpers. those were never C    |
| 🟧  |         6 | right bytes, but the source still breaks a rule. they're the to-do list |

one honest exception: `FrameGoEntitys`, one of the orange ones, is checked with a copy of the original's machine instructions (`decomp/module-05/frame-go-entitys-asm.c`), not C. the readable C version sits next to it, and that's the one the port runs. its bytes are close to the original but not identical.

`pnpm docs:art` draws this map, the diagram and the banner from `decomp/status.json`. [docs/decomp.md](docs/decomp.md) has the details of the check.

## mods

a mod never edits the game code. the port stops at certain moments and asks whether a mod has something to say; with the mod off, the original answer is used. some of those moments are wrappers the linker puts around a game function, others are `C2R_PORT` lines like the ones above. this is the whole Streamlined death menu mod, which hides the Recovery Book row when you don't have one:

```lua
local mod = ...
mod.filter("death_menu_rows", function(mask, book_count)
  if book_count == 0 then
    return mask & ~2
  end
  return mask
end)
```

the original sold its Chro currency for money, through a server that's gone. nothing here talks to a store or a server.

[docs/make-a-mod.md](docs/make-a-mod.md) takes you from nothing to a working mod. [docs/modding.md](docs/modding.md) lists everything a mod can do.

## about the AI help

AI wrote a lot of the code and the text here. the byte check doesn't care who wrote what: it passes or it doesn't. but it only covers `decomp/`, compiled the way the original was. the port, its `C2R_PORT` parts, the mods and the guides are only as good as their testing, so if something's off, [tell us](CONTRIBUTING.md).

## help out

try the port and tell us what breaks, clean up some decomp code, or write a mod. [CONTRIBUTING.md](CONTRIBUTING.md) explains how.

## license

the code written for this project (`port/`, `mods/`, `tools/`, `docs/`) is [MIT](LICENSE), except files that carry their own notice. `decomp/` and `port/recovered/` come from the original game: we claim no rights to them and can't grant you any. third-party code keeps its own license, see [docs/third-party-notices.md](docs/third-party-notices.md).
