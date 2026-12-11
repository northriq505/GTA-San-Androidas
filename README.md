# GTA San Androidas

**The original 2004 GTA San Andreas, PC version, running natively on Android phones.**

![Main menu on Android](docs/images/main-menu.jpg)

GTA San Androidas takes **your own copy** of the PC game (`gta_sa.exe` 1.0 US) and *statically
recompiles* it from x86 to native ARM64 code. The result runs on Android with the PC content, the PC
menus and the classic PC mods built in, plus a modern graphics layer (Vulkan, upscaling, custom GPU
drivers) designed for phones.

> This repository contains **no game code and no game assets**. You need a legal PC copy of
> GTA San Andreas. The APK you build contains data derived from your copy: keep it to yourself.

---

## Which GTA San Andreas is this?

This is the **original 2004 game**: the PC release (`gta_sa.exe` 1.0 US, the 2005 PC version of
the 2004 PS2 original). It is **not** the 2013 mobile remaster (War Drum Studios' Android/iOS
port, `libGTASA.so` v2.10), and it does not use, need or contain anything from it.

| | GTA San Androidas | 2013 mobile port |
|---|---|---|
| Game code | PC 1.0 `gta_sa.exe`, recompiled to ARM64 | Separate mobile codebase |
| Content | PC assets, PC menus, PC radio and UI | Mobile assets and touch UI |
| Mods | SilentPatch, Widescreen Fix, Project2DFX built in | None |
| Renderer | Vulkan or OpenGL ES (ANGLE) emulating D3D9 | Mobile OpenGL ES 2 |

---

## Screenshots

| | |
|---|---|
| ![Gameplay on OpenGL ES (ANGLE)](docs/images/gameplay-opengl.jpg) | ![Gameplay on native Vulkan with the Turnip driver](docs/images/gameplay-vulkan-turnip.jpg) |
| **OpenGL ES on ANGLE.** The on-screen counter shows the FPS and the active graphics API. | **Native Vulkan with Turnip** (Mesa's open driver for Adreno GPUs), loaded at runtime. |
| ![Gameplay on native Vulkan with the Qualcomm driver](docs/images/gameplay-vulkan-qualcomm.jpg) | ![The MODERN options hub](docs/images/modern-menu.jpg) |
| **Native Vulkan with the phone's own Qualcomm driver.** | **The MODERN menu**, inside the game's own options. Every setting is changed from the game, with no launcher needed. |
| ![Display Advanced menu with the MODERN entry](docs/images/display-advanced.jpg) | |
| **Options → Display Setup → Advanced** is where the MODERN menu lives, next to the original options. | |

*Screenshots: vivo V2244 (Adreno 619), a mid-range 2022 phone.*

---

## Features

### The real PC game, recompiled
- **Static recompilation.** Every function of `gta_sa.exe` is lifted to LLVM IR (with Remill) and
  compiled ahead of time to an ARM64 shared library (`libgta_sa_native.so`). There is no emulator and
  no JIT at run time.
- **A host runtime** (`libma_host.so`) provides what Windows used to: files, threads, timers,
  input, DirectSound and **Direct3D 9**. D3D9 calls are translated to the phone's GPU API.
- **Patches as data.** Fixes and mods are applied through a declarative manifest (`manifest/*.yaml`)
  of hooks, byte pokes and function replacements. Nothing edits your executable.

### Built-in classic PC mods
- **ModLoader and CLEO** (this fork, branch `feature/modloader-cleo`): a native
  ModLoader for loose files and `.img` archive entries, plus a native CLEO
  runtime for `.cs` scripts. See [MODLOADER-CLEO.md](MODLOADER-CLEO.md).
- **SilentPatch** (CookiePLMonster): hundreds of bug fixes, including a frame limiter and the
  high-frame-rate fixes for physics, wheels and swimming.
- **Widescreen Fix** (ThirteenAG): correct aspect ratio for the world, HUD, radar and menus on
  wide phone screens such as 20:9.
- **Project2DFX** (ThirteenAG): distant lights and draw-distance improvements.

### Graphics
- **Two renderers.** Native **Vulkan** (the default) or **OpenGL ES on ANGLE**, which is GLES running
  on top of Vulkan. ANGLE is the reference path: it avoids the frame corruption that Adreno's own
  GLES driver produces with this game.
- **Custom Vulkan drivers**, in the style of emulator apps. Import a driver package, such as **Turnip**
  (Mesa), from a ZIP and select it. Loading uses libadrenotools, and a crash-loop guard falls back to
  the system driver.
- **Upscaling.** The 3D world can render below native resolution and be upscaled with **AMD FSR 1**
  (EASU + RCAS), **Snapdragon GSR 1**, bicubic or bilinear, using presets from Ultra Quality to
  Performance. The HUD stays at native resolution. *(Being polished: see Status.)*
- **On-screen counter** showing the FPS and the active API, for example
  `60 FPS · OpenGL ES (ANGLE)` or `45 FPS · Vulkan (Turnip)`.

### The MODERN menu
The MODERN menu lives inside the game, under **Options → Display Setup → Advanced → MODERN**.

| Page | What it does |
|---|---|
| **Graphics** | Quality preset, anisotropic filtering, trilinear filtering, texture quality, vegetation density, mirror/reflection resolution, field of view, upside-down screen effect. |
| **Upscaling** | Upscaler (native / bilinear / bicubic / FSR 1 / SGSR 1), render-scale preset, sharpness. |
| **Performance** | Wheel and swimming high-FPS fixes, parallel texture decoding, render thread, streaming memory budget, **renderer (Vulkan / OpenGL)**. |
| **Hub** | Frame limit (30 / 60 / uncapped), FPS counter, anti-aliasing, restore defaults. |

Settings are saved and survive restarts. Options marked **(R)** apply on the next start.

### Phone-friendly
- Thermal and battery awareness through Android Performance Hints and the thermal API. It only
  ever lowers the frame cap and never raises it.
- The title menu is paced at the frame limit, so the menu screen does not drain the battery.
- Native panel resolution, with the display cutout handled.

---

## Status

Work in progress, tested on a **vivo V2244** (Adreno 619, Android 15). A Snapdragon 8 Gen 2 phone
was reported at about 60 FPS.

| Area | State |
|---|---|
| Boot, menus, gameplay, saving | Working |
| OpenGL ES (ANGLE) renderer | Working (reference) |
| Native Vulkan, Qualcomm and Turnip drivers | Working (recently fixed: ring buffers, fences, texture uploads, rotation) |
| HUD | Stock PC HUD with the Widescreen Fix |
| Any resolution from the in-game menu | In progress |
| All upscalers correct at every preset | In progress |
| Touch controls | Not yet (use a gamepad or keyboard) |

---

## How it works

```
gta_sa.exe (your copy, PC 1.0 US)
   │  sa-verify      checks the exact executable
   ▼
sa-recomp            x86 → LLVM IR (Remill) → ARM64, + manifest patches/mods
   │
   ▼
libgta_sa_native.so  the game, as native ARM64 code
   +
libma_host.so        Win32 + DirectSound + Direct3D 9 → Vulkan / OpenGL ES (ANGLE)
   │
   ▼
GTA San Androidas APK  (com.sanandroidas.game) + your game files imported into the app
```

---

## Building it yourself (Linux x86_64 → Android)

Requirements: Clang/LLVM 23, CMake, Ninja, OpenSSL, Android SDK build-tools and
**NDK 29.0.14206865**, an ARM64 Android device with USB debugging, and your PC game folder.

```bash
# 1. Remill (pinned) and the Linux tools
LLVM_MAJOR=23 LLVM_PREFIX=/usr tools/recomp/setup-remill.sh
export ANDROID_NDK_ROOT="$HOME/Android/Sdk/ndk/29.0.14206865"
export ANDROID_NDK_SYSROOT="$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/sysroot"
cmake --preset linux-dev -DMACANDREAS_REMILL_PREFIX="$PWD/.cache/remill"
cmake --build --preset linux-dev && ctest --preset linux-dev

# 2. Recompile your game and build your personal APK (about 10 minutes)
tools/android/build-game-apk.sh "/path/to/GTA San Andreas"

# 3. Install it and import your game files into the app (private app storage)
adb install -r --no-incremental out/android-game/GTASanAndroidas-personal.apk
tools/android/import-game.sh "/path/to/GTA San Andreas"
```

Optional: put a square PNG at `.cache/branding/icon.png` to use it as the launcher icon. The file
is git-ignored. More detail is in [docs/android.md](docs/android.md), with the work log in
[docs/modern/TASKS.md](docs/modern/TASKS.md).

---

## Repository layout

| Path | Contents |
|---|---|
| `tools/recomp/sa-recomp` | The static recompiler (lifter, IR fixups, codegen). |
| `runtime/` | Guest runtime, settings, PE loader, Android runtime probe. |
| `host/src/` | Host runtime: Win32 emulation, audio, input, native mods (`native/`), D3D9 layer and renderers (`gfx/`, `gfx/vk/`). |
| `manifest/` | Declarative patches and mods (SilentPatch, Widescreen Fix, Project2DFX, menu). |
| `mods/settings.yaml` | Every user setting: schema, defaults, notes. |
| `android/` | The Android app (Java), APK build script. |
| `analysis/sa-1.0us` | Function and jump-table analysis of the 1.0 US executable. |
| `docs/` | Design notes, audits and the macOS readme ([docs/MACOS.md](docs/MACOS.md)). |

---

## Credits

- **[MacAndreas](https://github.com/chocoguy/MacAndreas)** by chocoguy: the static-recompilation
  port of GTA SA to Apple Silicon this project is built on. The macOS version still lives in this
  tree, see [docs/MACOS.md](docs/MACOS.md).
- **SilentPatch** by CookiePLMonster, **Widescreen Fix** and **Project2DFX** by ThirteenAG:
  reimplemented as manifest patches.
- **Remill** (Trail of Bits) and **LLVM**: lifting and code generation.
- **ANGLE** (Google): OpenGL ES on Vulkan.
- **libadrenotools** (bylaws) and **Mesa Turnip**: custom Vulkan driver loading.
- **AMD FidelityFX Super Resolution 1** and **Qualcomm Snapdragon Game Super Resolution**: upscalers.
  See `host/src/gfx/THIRD_PARTY_*.md` for their licences.
- **[gtasa-pc-matching](https://github.com/Almamu/gtasa-pc-matching)** (Almamu) and
  **gta-reversed**: used as references for the game's internals. Their code is not copied.

GTA San Andreas is a trademark of Take-Two Interactive / Rockstar Games. This project is not
affiliated with or endorsed by them.

## License

[GNU GPL v3](LICENSE).
