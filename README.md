# sticktoss: NHL Legacy on PC

A native **PC port of NHL Legacy** (Xbox 360), produced by static recompilation: the original game's code is
translated into a native Windows program with ReXGlue rather than emulated.

sticktoss is a fork of [puckhead73/nhl-legacy-recomp](https://github.com/puckhead73/nhl-legacy-recomp) and starts from
its v0.6.0 release. What changed since then is in the **[CHANGELOG](CHANGELOG.md)**; the latest version is **1.1.1**.

> ⚠️ **You must provide your own legally dumped copy of the game.** This project
> ships **no game content** of any kind. **Piracy is not condoned** — do not
> ask for, share, or use illegally obtained game files. This project is not
> affiliated with or endorsed by EA or Microsoft.

## What you get

- **60 fps in live play** on a mid-range PC (measured on an i7-9700 with an RTX 2070). Replays and cutscenes run at 30,
  as the game was made.
- **Vulkan renderer** with **AMD FidelityFX** (FSR upscaling / CAS sharpening), softer shadows and optional
  **supersampling** up to 2×.
- **In-game overlay** — performance, display (fullscreen / borderless, monitor) and rendering settings, and an editor for the
  game engine's own values. Open it with **F1** or the controller's Guide / PS button.
- **Correct movies and sound** — the intros and replay transitions are decoded by the game itself again, and the sound
  blips and dropouts are fixed.
- **Loose files** — files in the game folder's `_compiled` tree are used instead of the packed archives, so assets can be
  inspected and replaced.
- **Online play against a friend (experimental, newer than 1.1.1)** — the game's own online head-to-head match, without
  Xbox or EA servers and without opening router ports for the players. One person runs a small server: see
  **[netplay-server](netplay-server/README.md)**. Off by default; so far only tested with two copies on one PC.

**Known limits:** only exhibition games have been tested properly; the tutorial, seasons, Be a Pro and GM have not. Play
with a controller; keyboard play is not set up. Quit with **F1 → Exit Game**, because closing the window ends the game at
once. The overlay's *Lighting / Color Grade* section has no effect in builds made from this source.

## Requirements

- Windows 10 / 11, 64-bit. For Linux and Steam Deck see [below](#linux-and-steam-deck).
- A **Vulkan GPU with `VK_EXT_fragment_shader_interlock`**. Without it, matches are drawn black.
- A processor with AVX2 (Intel from about 2013, AMD from about 2015)
- The [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe)
- ~10 GB free disk space for the game, more for building
- **Your own dumped copy of NHL Legacy** — a raw `.iso` of your disc, or an extracted game folder containing `default.xex`

## Getting started

**There is no ready-made download of sticktoss yet.** Its versions are tags in the source code, so for now you build it
yourself. The original project does offer a [download (v0.6.0)](https://github.com/puckhead73/nhl-legacy-recomp/releases);
it has none of this fork's changes, but its installer is the easy way to unpack your game.

1. **Unpack your game** with the original project's `nhl-legacy-builder.exe`: double-click it for prompts, or use a terminal:

   ```
   nhl-legacy-builder install --iso "C:\dumps\NHL Legacy.iso" --out "C:\Games\NHL Legacy"
   ```

   (Use `--from "C:\path\to\extracted folder"` instead of `--iso` if you already have an extracted game folder.)
2. **Build sticktoss** by following **[BOOTSTRAP.md](BOOTSTRAP.md)**. The portable toolchain route needs no Visual Studio and
   takes one file (`amd_fidelityfx_vk.dll`) from the install you made in step 1;
   the build steps take about an hour on an i7-9700.
3. **Start it** with the game folder from step 1:

   ```
   out\build\win-amd64-vk-opt\nhllegacy.exe --game_data_root "C:\Games\NHL Legacy\game"
   ```

   If `ffmpeg.exe` is on your `PATH`, set the environment variable `NHL_VP6_BRIDGE=0` first. It switches off an old movie
   workaround that is no longer needed.

To check that a dump is supported without installing it:

```
nhl-legacy-builder verify --iso "C:\dumps\NHL Legacy.iso"
```

The port is recompiled from one specific vanilla image of the game, so the builder checks your `default.xex` by hash. A
different region, a modified dump, or one with a title update applied will not pass.

## Linux and Steam Deck

The original project's release runs on Linux through **Steam + Proton 11.0**; community-tested guides are in
**[docs/linux.md](docs/linux.md)**. This fork's own builds have not been tried there yet.

## For developers

- **[DEV-README.md](DEV-README.md)** — layout, builds, packaging and gotchas
- **[docs/current-status.md](docs/current-status.md)** — what is current: renderer, SDK patches, default settings
- **[ROADMAP.md](ROADMAP.md)** — test sessions with measurements, open problems and the plan

## Legal

You must own NHL Legacy and dump your own copy. No game assets are included or
distributed with this project, and none will be provided. This is a fan
preservation/portability effort, not affiliated with or endorsed by EA or Microsoft.
Licenses of bundled components are in [THIRD-PARTY-NOTICES.txt](release/THIRD-PARTY-NOTICES.txt).
