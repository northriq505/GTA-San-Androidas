# ModLoader and CLEO for GTA San Androidas

This branch (`feature/modloader-cleo`) adds a native **ModLoader** and a native
**CLEO runtime** to the GTA San Androidas host, so PC-style GTA SA mods can be
used on the Android port. Both are implemented as ARM64 host code — the PC
ModLoader binary (`.asi`/`.dll`) and the PC CLEO binary cannot run here, because
there is no Windows x86 process for them to attach to. See
[CONTRIBUTORS.md](CONTRIBUTORS.md) for who built this.

> **What this repository does NOT contain:** no game code, no game assets, no
> `gta_sa.exe`, no `libgta_sa_native.so`, no personal APK, and no mod files
> (`.dff`, `.txd`, `.cs`, …). You still need your own legal PC copy of GTA SA
> 1.0 US, and any mod you install must come from your own copy. The APK you
> build contains data derived from your copy: keep it to yourself.

## Background: why a native re-implementation

GTA San Androidas statically recompiles `gta_sa.exe` 1.0 US to an ARM64 shared
library (`libgta_sa_native.so`) and runs it under a host runtime
(`libma_host.so`) that emulates Win32, DirectSound and D3D9. The original
Windows x86 mod loaders therefore have nothing to load into:

- PC ModLoader is a Windows `.asi` that hooks `LoadLibrary` and patches x86
  addresses. Neither exists in the AOT ARM64 host.
- PC CLEO is a Windows `.asi` that injects an SCM interpreter into the running
  `gta_sa.exe`. Same problem.
- PC `.asi`/`.dll` mods and MoonLoader/SAMPFUNCS (SA-MP) are separate porting
  jobs, one mod at a time. They are **not** covered by this branch.

So ModLoader and CLEO are re-implemented here as host features that use the
host's own file and function hooks. A mod is a folder you drop next to the game
data; the host redirects the game's file reads and runs script threads.

## Layout on the phone

Since 2026-12-11 the game data lives in shared storage, reachable from a file
manager (like the GTA SA Android "unprotected" layout):

```
/storage/emulated/0/Android_unprotected/data/com.sanandroidas.game/
├── game/        # your PC game files (429 files, ~5 GB)
├── modloader/   # ModLoader mods (this branch)
├── cleo/        # CLEO scripts (this branch)
└── user/        # saves and user files
```

That needs **All files access** (`MANAGE_EXTERNAL_STORAGE`, granted manually
in Settings); `GameActivity` checks it before starting and opens the Settings
page when it is missing. The old private copy under `files/game` is never
deleted by the app — the in-app migration only copies it.

Both `modloader/` and `cleo/` are scanned once at startup; adding a mod or a
script needs a full game restart (force-stop, not resume).

## ModLoader v1 — loose files

PC ModLoader mods are folders that mirror the game tree:
`modloader/<mod-name>/data/handling.cfg`, `modloader/<mod-name>/models/...`,
and so on. Version 1 supports **loose files only**: files the game opens
directly by path (`data/*`, `*.cfg`, `*.dat`, `*.gxt`, loose `*.txd`, …).

How it works (`host/src/win32/paths.cpp`, `host_path_for()`): every guest path
under the game root is first looked up in the mod folders (sorted
alphabetically, case-insensitive; when two mods replace the same file, the
later folder wins). If found, the mod copy is used; otherwise the original
game file is used. Each override is logged once per distinct file:

```
[MOD] override "data/handling.cfg" -> "modloader/<mod-name>/data/handling.cfg"
```

Only regular files are overridden, so directory listings still enumerate the
game folder only. A hit/miss cache per path keeps the lookup cheap for files
the game opens dozens of times per second (audio streams). One caveat: the
hook does not distinguish reads from writes, so if the game ever wrote to a
game file that a mod overrides, the write would land in the mod copy — in
practice the game writes saves to `user/`, not to the game folder.

Limits of v1: files **inside** `.img` archives (`models/gta3.img`,
`player.img`, `gta_int.img`) cannot be replaced — that is v2. `.asi`/`.dll`
and `.cs` files are ignored — `.asi`/`.dll` need per-mod native ports and
`.cs` needs the CLEO runtime below.

## ModLoader v2 — entries inside `.img` archives

Most car/skin/map-model mods ship their files inside `gta3.img`, and the game
reads those by **CdStream sector**, not by filename. Version 2
(`host/src/win32/img_archive.{hpp,cpp}`, wired into `host/src/win32/files.cpp`)
handles that:

- The archive directory is parsed once per process. `gta3.img` is VER2 with
  **16,316 entries** (32 bytes each: sector offset, sector size, 24-byte name).
- When the game reads the directory, entries that have a replacement are
  served with their **patched size**. This matters because replacements are
  usually far larger than the originals (for example `laepetrol1a.dff` is
  2.8 MB replacing a 65 KB entry, `barrio1_lae.txd` is 3.5 MB replacing a
  549 KB entry) — a plain byte redirect would truncate them.
- When the game reads or memory-maps a replaced entry, the bytes come from the
  mod file `modloader/<mod>/<archive>.img/<entry>` instead of the archive
  sectors; the tail of the last sector is zero-padded. Cross-entry reads,
  partial reads and EOF are handled, and unreplaced entries read from the
  archive exactly as before.
- Each replaced entry is logged once (not once per read, to avoid flooding):

```
[MOD-IMG] replaced "laepetrol1a.dff" (286... bytes) in gta3.img
[MOD-IMG] gta3.img: 16316 entries, 25 replaced
```

Mod resolution is the same as v1 (alphabetical, later mod wins,
case-insensitive) and works for any VER2 archive, not just `gta3.img`.

Limits of v2: **new entries are not supported** — a file that is not already
in the archive's directory (for example `shalat.ifp`) is skipped and logged.
Only VER2 archives are supported. `GetFileSize` still reports the archive's
original size, and `FindFirstFile` still enumerates the game folder only.

The unit test (`host/src/win32/img_archive_test.cpp`) covers the parser and
the redirect logic on a synthetic archive and on a real `gta3.img` header
dump, and it passes (`ALL CHECKS PASSED`). It uses no game assets.

## CLEO — a new SCM runtime (Stage 1 and 1.1)

CLEO `.cs` files are SCM bytecode. The runtime (`host/src/native/cleo.{hpp,cpp}`,
~800 lines) is a fresh interpreter for the recompiled PC game — the existing
CLEO64 runtime for the Android 2.10 mobile game does not apply here.

- **Loader:** one `.cs` file in `cleo/` becomes one script thread. Threads tick
  once per in-game frame from `frame_pacing` in `host/src/native/silentpatch.cpp`
  (at most 4096 instructions per thread per frame). A thread that hits an
  unknown opcode stops itself with a log line — it never crashes the game.
- **Interpreter:** pre-decoded instructions, labels (negative = relative,
  non-negative = absolute), `IF` with AND (1–8) / OR (21–28) and NOT (opcode
  bit 15), locals 32/33 as TIMERA/TIMERB (auto-incrementing game milliseconds),
  globals 8 (`$PLAYER_CHAR` = 0) and 12 (`$PLAYER_ACTOR` = the player ped,
  resolved every tick). `wait` uses the game timer; `wait 0` means next frame.
- **41 opcodes are implemented** (0001, 0002, 0006, 000A, 0019, 004C, 004D,
  004E, 0050, 0051, 009A, 00D6, 00DF, 00E1, 00FE, 0110, 0172, 0173, 01B9, 01C2,
  01F7, 0247, 0248, 0256, 038B, 0395, 03A4, 03BF, 04C4, 04EB, 04ED, 04EE, 04EF,
  0605, 0615, 0618, 061B, 0687, 070D, 0812, 0AB0). Real implementations include
  ped spawning (009A, reusing the spawn pattern proven by the CoopAndreas
  port), model loading (0247), and ped removal (01C2). Animations (0605/0812)
  and several unknown opcodes are **log-and-skip** for now.
- **Input:** keyboard keys reach the runtime through Java `dispatchKeyEvent` →
  `nativeKey` → `set_vk`, read by opcode 0AB0. Stage 1.1 added a probe that logs
  each distinct key once when it first reaches the host, so a dead key can be
  told apart from a dead script:

```
[CLEO-INPUT] key 'j' android=38 vk=0x4A down
[CLEO-INPUT] vk=0x4A down (set_vk)
```

### The loader bug found by Stage 1.1

The first live test (pressing J+M, nothing happened) looked like an input
problem, but the real cause was a **loader bug**: `load_script()` recomputed
each instruction's end but forgot the 1 type byte per argument, so the first
instruction (10 bytes) was measured as 9. The decoder landed on the last
letter of the thread name and read fake opcodes `0x0148`/`0x0153`, and **zero
threads loaded** (`CLEO Tahap 1 active: 0 thread(s)`). The fix is one line per
case: strings advance `p += 2 + len`, other arguments `p += 1 + size`. The
Python disassembler used for the Stage 1 simulation did not catch it because
it decoded correctly — only the C++ loader had the bug.

## What is proven live (2026-12-11, POCO X5 5G)

Tested on a real phone, not just built:

- **ModLoader v1:** `LAe.ide` + `LAe.IPL` from the SPBU mod override correctly
  (`[MOD]` lines, world loads). Only vanilla models referenced by those files
  appear (fence, flowers) — the custom SPBU models need v2.
- **ModLoader v2:** SPBU full (8 `gta3.img` entries) + DYOM Skin (18 entries)
  installed; log shows `16316 entries, 25 replaced` plus 1 expected skip
  (`shalat.ifp`, a new entry). The Pertamina gas station renders in full
  (price tower, pumps, canopy) and DYOM ped skins appear (for example a ped in
  an orange "12" jersey). In-game 39–54 FPS, zero `ReadFile FAILED`, zero
  crashes from the mods.
- **CLEO 1.1:** after the loader fix, the test script `jamaah.cs` (5 peds spawn
  on a key press, removed after ~34 s via TIMERB) works end to end: 5×
  `create_char` (models 105/106/107/285/98), 5× `removed ped` (01C2), 0 peds
  leaked, zero crashes. The key probe proves the key reaches the host.

## What is NOT done yet

- **CLEO animations:** ped animations (0605/0812) are log-and-skip, so spawned
  peds stand still (no praying, no gestures). That is Stage 2.
- **Short key taps** can be missed by the once-per-frame poll; a key-down latch
  is planned so a tap is not lost between frames.
- **More opcodes:** larger scripts (Cheat Menu, Spedometer, Madara jutsu,
  mosque congregation logic, Pocong race) are still blocked on opcodes not yet
  implemented. The inventory of all 42 `.cs` files (822 opcode uses, 77 distinct
  opcodes) is in the local test notes; each new script unblocks the opcodes it
  needs.
- **The old audio-stream crash is unrelated:** entering a car can still crash
  with `SIGSEGV at guest 0x00000011, eip~0x004f1619` in the interpreter-delegated
  audio stream thread (`sub_004f1290`/`sub_004f15c0`). It predates ModLoader and
  CLEO (first seen on a vanilla build), is triggered by opening an audio stream
  (radio `RG`, `MH`, cutscene), and shows zero `[MOD]`/`[MOD-IMG]` lines near
  the crash. Fixing it means debug instrumentation or re-lifting that region —
  it is not a ModLoader/CLEO bug, and muting the radio alone does not fix it.

## How to use it

1. Build the host and package your personal APK exactly as in the main
   [README](README.md) (your own `gta_sa.exe` 1.0 US, local build only — the
   APK and `libgta_sa_native.so` must never be uploaded anywhere).
2. Put mods in `Android_unprotected/data/com.sanandroidas.game/modloader/<mod-name>/`,
   mirroring the game tree — loose files directly, `.img` entries under
   `<archive>.img/` (for example `gta3.img/laepetrol1a.dff`).
3. Put CLEO scripts in
   `Android_unprotected/data/com.sanandroidas.game/cleo/*.cs`.
4. Restart the game completely (force-stop, not resume).
5. Check `adb logcat` for `[MOD]`, `[MOD-IMG]` and `[CLEO]` lines. If a script
   does nothing, check `[CLEO] loaded` first (a missing line means the loader
   rejected it) and `[CLEO-INPUT]` second (a missing line means the key never
   reached the host).

## Building just the host (no game needed)

The GitHub Actions workflow (`.github/workflows/host-android.yml`) builds only
the open-source host runtime `libma_host.so` (NDK 29.0.14206865, API 30) and
uploads it as an artifact. It never sees your `gta_sa.exe`, your game files,
or your APK. Game recompilation and APK packaging stay local.

## Files changed on this branch

- `host/src/win32/paths.{hpp,cpp}` — ModLoader v1 override + `modloader_root()`
  / `cleo_root()` / `mod_directories()` shared scan.
- `host/src/win32/files.cpp` — V2 `.img` provider, `ReadFile`/`MapViewOfFile`
  redirect, per-file read-failure diagnostics.
- `host/src/win32/img_archive.{hpp,cpp}` + `img_archive_test.cpp` — V2 parser
  and unit test.
- `host/src/native/cleo.{hpp,cpp}` — CLEO runtime (Stage 1 + 1.1 loader fix).
- `host/src/native/silentpatch.cpp` + `manifest/silentpatch.yaml` —
  `cleo_frame_tick` wiring and the `CdStreamGetStatus` hook (ignores the
  `+0x10` read-failure field that livelocked the loader; the underlying read
  failure is still logged by the host ReadFile diagnostic).
- `host/src/crash.cpp` — crash diagnostic identifying the model whose bbox
  pointer is null.
- `host/src/input/input_state.cpp`, `host/src/platform/window_android.cpp` —
  `[CLEO-INPUT]` key probe.
- `host/CMakeLists.txt` — new sources.
- `android/app/.../GameActivity.java`, `AndroidManifest.xml` — game data in
  `Android_unprotected` (All-files access + in-app migration from private
  storage), which is what makes `modloader/` and `cleo/` reachable.
- `android/build-apk.sh`, `tools/android/import-game.sh`,
  `tools/recomp/sa-recomp/CMakeLists.txt`,
  `host/src/gfx/vk/{arm_asr,shaderc}.cmake` — small build/import fixes
  (UTF-8 javac, per-file size check on import, LLVM link fix, shader build
  limits) found while doing this work.
