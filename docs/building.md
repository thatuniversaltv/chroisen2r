# building

the build runs on Linux (x86-64). everything needs your own Chroisen2 **1.0.6 APK**; other versions are refused.

## what you need

- Node 24 or newer and pnpm. the repo asks for pnpm 11; a newer pnpm fetches that by itself
- `tar`, `unzip`, `7z` and binutils
- gcc
- zlib, FreeType and SDL3 development files

the port builds as a 32-bit program by default, like the original. that needs the 32-bit versions of those libraries. on Arch (with multilib enabled):

```sh
sudo pacman -S nodejs pnpm base-devel unzip 7zip gcc lib32-gcc-libs lib32-glibc lib32-zlib lib32-freetype2 lib32-sdl3
```

the 64-bit build (`--arch x86_64`) needs none of the `lib32-` packages, just the normal `zlib freetype2 sdl3`. if your distribution makes 32-bit libraries hard to get, take that one. we've only built on Arch; elsewhere the packages have other names.

without SDL3 you still get a program that can play scripts without a window, but no launcher. `port:build` tells you when that happens.

## first build

```sh
pnpm install
pnpm decomp:setup --apk /absolute/path/to/Chroisen2.apk
pnpm decomp:verify
pnpm port:build
pnpm port:replay
```

`decomp:setup` downloads two old NDKs from Google (about 820 MB) into `out/downloads/`, checks them, and copies your APK to `inputs/original/`. the port build needs the output of `decomp:verify`, because it uses the relink to pick one definition of each function.

`port:replay` plays a new game without a window: title, opening, save, fresh start, load. it should end with PASS.

## play

```sh
pnpm port:run
```

the launcher asks for your APK, then starts the game. the program is `out/port/release/chroisen2-port`. more options are in [port/README.md](../port/README.md).

## 64-bit

```sh
pnpm port:build --arch x86_64
pnpm port:replay --arch x86_64
pnpm port:run --arch x86_64
```

the program goes to `out/port/x86_64-release/`.

## android

```sh
pnpm android:setup --accept-sdk-licenses
pnpm port:android:build
```

this needs `curl` and `make` too, and the output of `pnpm decomp:verify`. the flag means you agree to [Google's SDK license](https://developer.android.com/studio/terms).

the setup downloads a JDK, the Android SDK and NDK, Gradle, SDL2, FreeType and libiconv into `out/android-toolchain/` (about 3.5 GB unpacked). the first build also fetches Google's Android plugin for Gradle, and Gradle checks each file of it against a SHA-256 list in the repo. once the dependencies are cached you can use `pnpm port:android:build --offline`. the result is a debug APK without game files; on the phone it asks for your 1.0.6 APK. see [port/android/README.md](../port/android/README.md).

## web

```sh
pnpm port:web:build
pnpm port:web:serve
```

this also needs Python 3, `curl` and `tar`. the first build downloads Emscripten 4.0.15 into `out/web-toolchain/` (about 1.8 GB unpacked). open the address it prints and pick your 1.0.6 APK. the page reads it in your browser and never uploads it, and your saves stay in that browser. the page itself is in `dist/port-web/` and has no game files.

`pnpm port:web:replay` runs the same scripted game as `port:replay`, on the web engine. `pnpm port:web:test` plays the page in a browser without a window; run `pnpm exec playwright install chromium-headless-shell` once first, or point `C2R_CHROMIUM` at a Chromium you already have.

## iOS

this needs two machines: your Linux PC, where you've run `pnpm decomp:verify`, and a Mac with Xcode and CMake that you can reach over SSH with a key.

```sh
pnpm port:ios:build --host you@your-mac
```

it copies the source to the Mac and makes an unsigned app for the simulator. to put it on a real iPhone or iPad, add `--device` and sign it yourself. the app asks for your 1.0.6 APK. [port/ios/README.md](../port/ios/README.md) says what has been tested.

what it puts on the Mac goes into one folder, `chroisen2r-ios-port` in your home folder there. `--remote DIR` picks another one.

```sh
pnpm port:ios:test --host you@your-mac
```

this plays a new game, a save and a load in the simulator, without a window or sound. it copies your APK to that folder for the run and removes it afterwards.

the Mac only builds and tests the iOS app. there's no macOS version of the game, and the other steps on this page need Linux.

## check your changes

```sh
pnpm test
pnpm typecheck
pnpm lint
```
