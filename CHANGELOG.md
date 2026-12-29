# Changelog

All notable changes to sticktoss are documented in this file. Newest first.

sticktoss is a fork of [puckhead73/nhl-legacy-recomp](https://github.com/puckhead73/nhl-legacy-recomp),
a static recompilation of NHL Legacy (Xbox 360) into a native Windows game. The fork starts from
that project's **v0.6.0** release; everything after it is listed here.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project
adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html). From 1.0.0 on, a release
with anything **Added**, **Changed**, **Deprecated** or **Removed** raises the minor version
(1.0.0 → 1.1.0); a release with only **Fixed** or **Security** fixes, documentation or dependency
updates raises the patch version (1.0.0 → 1.0.1); a change that needs you to do something when
updating (a setting to change, saves to move, a new build step) raises the major version
(1.x → 2.0.0). Each version is tagged in git (`v1.0.0`), and the links at the bottom compare each
version with the one before it.

## Branches

| Branch   | What it holds                                                                    |
|----------|----------------------------------------------------------------------------------|
| `1.0.0`  | The known-good 1.0.0 build, frozen. Use it to get back to a version that works.  |
| `master` | Ongoing work. New changes land here first, under **[Unreleased]** below.         |

## Milestones

| Versions | Milestone                                                                          |
|----------|------------------------------------------------------------------------------------|
| 0.6.0    | Upstream release this fork starts from (puckhead73/nhl-legacy-recomp)              |
| 1.0.0    | Builds on any PC from one folder; matches and beats the release's speed            |
| 1.1.0    | Steady 60 fps in exhibition games, clean movies, no more sound blips               |
| 1.1.1    | Sound no longer goes silent mid-game; no more drawing from old data (current)      |

## [Unreleased]

### Added

- **Online play against a friend (experimental, off unless switched on).** The game's own online head-to-head
  match works again without Xbox or EA servers. One person runs a small server, in a Proxmox container or with
  Docker ([netplay-server](netplay-server/README.md)); players type its address on the new *Online play* page of the F1
  menu and swap a 6-letter code. Nobody opens a router port: match packets go straight to the other player when
  both routers allow it, otherwise through the server. Both players need the same version of the game, the same
  game files and the same rosters; the page says so when something differs.
  Tested with two copies on one PC, on simulated bad lines too; not yet with two PCs or over a real internet line.

### Changed

- The game uses its own `log2f` instead of Windows': the same result on every PC (online play needs that), and
  faster.

### Fixed

- **A player you create had no photo** (`sdk/rexglue-readback-one-off.patch`, a new SDK patch: SDK rebuild, no
  codegen). The Be a Pro bio and season expectations showed an empty glow, the "Destined for greatness" billboard
  showed noise.
  - Cause: the game takes the photo as a copy of the whole screen when the player is applied. Our 3 MB limit
    (`NHL_VK_READBACK_MAX_LEN`) never hands pictures that large back to the game.
  - Now a large picture is handed back when it is a one-off: nothing that large went to its address in the last
    60 frames (at most four in a row). The screen buffers, rewritten all the time, are still skipped.
    `NHL_VK_RB_ONEOFF=0` turns this off.
  - A player created with an older version keeps the empty photo until you open and apply that player again.

## [1.1.1] - 2026-12-25 — sound no longer goes silent, no drawing from old data

**Updating from 1.1.0:** two new SDK patches. Reset the SDK tree
(`git -C third_party\rexglue-sdk checkout -- .`), run `scripts\setup_sdk.ps1`, rebuild the SDK
(`_ffx_sdk_configure.bat`, `_ffx_sdk_build_install.bat`), then rebuild the game. Codegen is not needed. Saves and settings need no change.

### Fixed

- **All sound could go silent until the game was closed**, seen at the end of a period
  (`sdk/rexglue-xma-damaged-packet.patch`).
  - Cause: now and then the game passes the sound decoder a piece of its crowd recording
    (`audio/sfx/crowds.ast`) that is cut from the wrong place. Why it does so is not known. On some of
    these pieces the SDK's decoder stepped back inside the packet and decoded the same part forever.
    One thread decodes every sound, so everything went silent, and the log grew by over 100 MB.
  - Now the decoder drops a damaged packet and goes on with the next one.
  - Tested on 2026-12-23 in a modified copy of the game with this runtime. Without the fix, one damaged
    packet put in on purpose silenced the game; with it, the sound went on after 20 of them. Two games
    were then played into the second period; damaged packets came up in both, without a loop.
- **Three period horns (sound banks 000, 001 and 100) should no longer lose a piece.** A sound frame
  whose header is split over two packets was skipped. Backported from upstream rexglue-sdk commit
  7098dd81 (PR #737), in the same patch. Found by checking the sound data; not compared by ear.
- **Player poses and movie frames could be drawn from old data** (`sdk/rexglue-sync-recheck.patch`).
  - Cause: a texture was marked up to date just before the SDK began to watch it for changes. A change
    in between was missed until the next one. Counted with V-Sync on: about 400 times in the opening
    movies, then about 300 times in three minutes of a match, where the sampled cases were all
    player bone data.
  - Now such a texture stays marked as old and is loaded again at its next use. Backported from
    upstream rexglue-sdk 36cd208e and b9211fe9. `NHL_VK_TEX_RECHECK=0` turns it off.
  - Whether the old data was visible on screen is not known.
- **Two smaller SDK faults, in the same patch.** Neither was seen to cause trouble in this game.
  - Shapes rewritten in place could be drawn with old contents (upstream cf75b896, part of 7e31d553).
    In 9.8 million checks during a game this did not happen once. `NHL_VK_VTX_RECHECK=0` turns it off.
  - The last new shaders of a session could be left unsaved (upstream cdc0d042).
  - Speed: tested on 2026-12-25 in a modified copy of the game, with the first two fixes switched on and
    off every 8 frames within two games (about 22,000 frames, V-Sync off): no measurable difference.

## [1.1.0] - 2026-12-22 — steadier frame rate, clean movies, no sound blips

**Updating from 1.0.0:** five new SDK patches were added, and one of them changes the recompiled
code. Reset the SDK tree (`git -C third_party\rexglue-sdk checkout -- .`), run
`scripts\setup_sdk.ps1`, rebuild the SDK (`_ffx_sdk_configure.bat`, `_ffx_sdk_build_install.bat`),
re-run `scripts\_codegen.bat`, then rebuild the game. Saves and settings need no change.

### Added

- **Optional faster drawing path ("host render targets") no longer shows a black rink.** Off by
  default; start the game with `NHL_VK_RT_PATH=fbo` to try it. The normal path (`fsi`) is unchanged.
  - Before: in a match only the scoreboard was drawn. The game clears depth with an edgeless quad
    between the two halves of the scene, and the fast path treated it as covering all of the video
    memory, scene included.
  - Now: when the fast path is chosen, the SDK works out the real size of those draws on the CPU
    (`execute_unclipped_draw_vs_on_cpu`) and answers the game's "is this visible?" queries with a
    fixed count (`occlusion_query_enable` off), which avoided match-load hangs in the author's tests.
  - **Not ready for normal play.** Tested here on 2026-12-08 (one period):
    - the rink and players draw correctly;
    - the scoreboard bar is stretched and misaligned (also in the pause-menu header), and the
      replay bar at the top is wrong;
    - the path keeps its own shader cache, so the first session built about 650 pipelines and
      paused often in the first minutes;
    - outside those pauses, more match seconds held 60 fps than on the normal path (about 53% vs
      40% in a rough comparison with a different game).
  - The author saw about one match load in six stall on a Steam Deck even with the fix.
  - Ported from upstream pull request
    [puckhead73/nhl-legacy-recomp#18](https://github.com/puckhead73/nhl-legacy-recomp/pull/18) by
    TannerHollis (unmerged upstream).
- **Smart slowdown skip, on by default.** The game draws some blur/bloom pictures several times
  in one frame. Copying each of them back to the CPU made the graphics card stop and wait, which
  caused the remaining dips to about 40 fps in goal celebrations and crowd shots. The game never
  reads those pictures on the CPU. The SDK now skips the copy for any picture that is drawn twice
  or more in one frame (`sdk/rexglue-readback-skip-multi.patch`, switched on in
  `src/nhllegacy_app.h`).
  - Tested in a full exhibition game on 2026-12-11: no visual issues. It skipped exactly the three
    pictures (0x1A6E9000, 0x1A10D000, 0x1A0D1000) that an earlier hand-made address list had
    found, so the address list (`NHL_VK_RB_SKIP`) is no longer needed.
  - Gameplay seconds: median 60 fps, 72% at 60 (1.0.0: 59.1 fps, 60% at 60). Replays and
    cutscenes run at 30 by design.
  - Each skipped picture is logged once (`[nhl-rb-skip] rule skip: dest=…`).
  - **Only exhibition games have been tested.** Other modes (Be a Pro, season, GM) still need a
    check. `NHL_VK_RB_SKIP_MULTI=0` turns the skip off.
- **Optional single-pass drawing, plus diagnostics** (from upstream PR #20; all off by default).
  - `NHL_SINGLE_PASS=1` draws the scene once instead of as two 640-wide halves. It loses the game's
    2× edge smoothing. Not yet tried in a full game here.
  - `NHL_VK_RTLOG=1` lists render targets and resolves.
  - `NHL_FPS_CAP` caps presents (off on Windows).
  - `NHL_GPU_WAIT_SLEEP_US` backs off GPU-wait spinning on the D3D12 path (off on Windows).

### Changed

- **Keyboard play is no longer a goal.** The controller is the supported input; `ROADMAP.md` and
  `docs/current-status.md` mark the keyboard items as dropped.
- **`ROADMAP.md` status table refreshed.** Thirteen rows still described 2026-11-16, before anything
  was built (for example "Build prerequisites: mostly missing"). They now match today: the portable
  toolchain, repeatable builds, booting and saves on this PC, the controller, audio, movies, read-back
  and measured performance, and which game modes are still untested.

### Fixed

- **Short sound blips are gone** (`src/xma_blip_fix.cpp`), clearest when scrolling the pause menu.
  - Cause: when the game started a sound, the SDK's audio decoder could report its still-empty
    buffer as full. The game then played about 35 ms left over from an earlier sound before the
    right one.
  - The fix corrects that answer only when nothing has been decoded since the decoder was reset.
    `NHL_XMA_BLIP_FIX=0` turns it off.
  - Tested on 2026-12-22 by recording the game's own sound mix: with the fix, 24 of 24 pause-menu
    presses were clean and identical; without it, 12 of 12 had the blip. 90 seconds of live play
    with the fix had no dropouts. The blips are gone by ear as well.
  - The SDK changed the same line in PR 738, in a broader way that is reported to hang another game
    (its issue 771), so this is a separate, narrower fix.
- **Movies decode correctly without ffmpeg.** The recompiler mistranslated the saturating pack
  instructions `vpkuwus` / `vpkuhus` when the result register was also a source: it overwrote the
  input while still reading it. The game's VP6 movie decoder (`sub_827C2848`) uses them, which is
  what striped and blocked the movies and the replay-transition logo. Backported upstream
  rexglue-sdk commit 6319e236 (v0.10.1, PR #449) as a fourth SDK patch,
  `sdk/rexglue-codegen-vpkus-alias-fix.patch`; after it, codegen must be re-run. Seen in game on
  2026-12-09: intro, menu and transition movies all clean with the ffmpeg bridge off
  (`NHL_VP6_BRIDGE=0`). The bridge stays in the code, still on by default, as a fallback.
- **Controller rumble is reported to the game correctly.** The SDK's SDL input driver was written
  for SDL2, where the rumble call returns 0 on success; with SDL3 it returns true on success, so
  every working rumble was reported to the game as a failure (and an unsupported one as success).
  The check is flipped in `sdk/rexglue-vp6-bridge-delta.patch`.
- **Fixes from upstream PR #20**
  ([puckhead73/nhl-legacy-recomp#20](https://github.com/puckhead73/nhl-legacy-recomp/pull/20) by
  TannerHollis, unmerged upstream), its Windows parts as three SDK patches:
  - **Lower idle CPU use** (`sdk/rexglue-idle-cpu-fixes.patch`): the timer queue sleeps until the
    next timer instead of spinning, and release builds skip a register-info lookup on every graphics
    register write.
  - **An audio wait can no longer hang** (`sdk/rexglue-xma-kick-wait-fix.patch`): the wait for the
    XMA decoder after a "kick" now has a time limit.
  - **The Share / touchpad button no longer opens the F1 overlay**
    (`sdk/rexglue-sdl-guide-mapping-fix.patch`): it was mapped to Guide. Checked in game on
    2026-12-11 with an Xbox Wireless Controller. F1 still opens the overlay; the fix does not touch
    the Guide button's mapping.

### Known issues

- The read-back skip is tested in exhibition games only; Be a Pro and GM still need a check.
- The tutorial, Be a Pro and GM modes are untested.
- With V-Sync off (for measuring only) goals and pucks can misbehave. Keep it on.
- Closing the window ends the game at once. Quit with **F1 → Exit Game**.
- The overlay's Lighting / Color Grade section does nothing in builds made from source.

## [1.0.0] - 2026-12-05 — sticktoss 1.0.0, the first stable release of the fork

The first version of the fork that builds reliably from source on a fresh PC and plays full games
smoothly at 60 fps with V-Sync on. Coming from upstream **v0.6.0**, the highlights:

- **Builds without Visual Studio**: one script downloads a pinned toolchain into a single folder,
  and the SDK patches apply reliably.
- **Text and the intro logo render correctly** in builds made from source; both were broken in the
  first from-source builds.
- **Faster than the v0.6.0 release**: our own engine file had been ~30% slower than the release's;
  now it is level with it, and the default read-back mode removes most of the remaining waits.
- **Steady 60 fps with V-Sync on** in live play on the test PC (i7-9700 + RTX 2070): median
  59.1 fps and 60% of gameplay seconds at 60, up from 42.6 fps and 22%.

Measured on full games with V-Sync on, PGO build, gameplay seconds only:

| Build                                 | Median fps | At 60 fps | Under 25 fps |
|---------------------------------------|-----------:|----------:|-------------:|
| First from-source PGO build           | 32.5       | —         | 5%           |
| + engine speed fix                    | 42.6       | 22%       | 7%           |
| + 1 ms Windows timer                  | 52.2       | 26%       | 2%           |
| + "safe fast" read-back (1.0.0)       | 59.1       | 60%       | 3%           |

About a fifth of gameplay seconds sit at exactly 30 fps in every build, including the original
release: the game itself runs replays and cutscenes at 30.

### Updating from upstream v0.6.0

- Saves and settings are untouched. Builds made from source keep their saves where the launch
  command points them (`--user_data_root`, `--cache_root`).
- Building from source: run `scripts\setup_toolchain.ps1` once (it creates the git-ignored
  `scripts\_env.local.bat`), then `scripts\setup_sdk.ps1`, then the usual build scripts. See
  `ROADMAP.md`, "First build on this PC", for the full order.
- Quit with the **F1 overlay → Exit Game**. Closing the window kills the game at once, which skips
  saving that session's newly built shaders (and the PGO profile in a profiling build).

### Added

- **Portable toolchain** (`scripts/setup_toolchain.ps1`): downloads LLVM 22.1.8, CMake 3.31.11,
  Ninja 1.13.2, embeddable Python 3.12.10 and, with `-AcceptMicrosoftLicense`, the MSVC runtime and
  Windows SDK (via xwin) into one folder. Every download is SHA-256 pinned, and the sources CMake
  would otherwise clone with Git are fetched up front. No Visual Studio or LunarG Vulkan SDK needed.
- **Portable mode** in `scripts/_env.bat`, switched on by the git-ignored `scripts/_env.local.bat`,
  plus `_ffx_import_prebuilt.bat` for the FidelityFX DLL.
- **`sdk/rexglue-vp6-bridge-delta.patch`**: the movie bridge's file-open hook
  (`NHL_VP6_LAST_OPEN`), the shared-memory race fixes, the extra buffer flag the movie textures
  need, and env-gated movie diagnostics, re-expressed on top of the title patch (the old
  `rexglue-vp6-sharedmem-fixes.patch` overlaps the title patch and cannot be applied after it).
- **1 ms Windows timer request** at startup. `NHL_TIMER_1MS=0` turns it off.
- **Read-back diagnostics**: `NHL_VK_RB_LOG=1` logs every image read back from the graphics card
  every 5 seconds (size, how often, time spent waiting); `NHL_VK_RB_SKIP` skips chosen ones for
  tests; `NHL_VK_RB_FAST_UNSAFE=1` restores the stock "fast" mode.
- **`ROADMAP.md`**: status review, test sessions with measurements, build notes and the plan.
- **This changelog.**

### Changed

- **Resolve read-back mode "full" → "safe fast"** (game default; `NHL_VK_READBACK_MODE` overrides).
  Images the game redraws exactly once per frame use the previous frame's finished copy instead of
  waiting for the graphics card; everything else (one-off equipment images, an image reused several
  times per frame) still waits, so equipment stays correct. Stock "fast" produced a wrong helmet;
  "full" spent about a third of the graphics thread's time waiting.
- **`scripts/setup_sdk.ps1`**: fetches the pinned SDK commit by SHA (it is not on any upstream
  branch), applies patches from LF-normalized copies, and checks the whole patch stack at once, so a
  correctly patched SDK is no longer reported as modified.
- **`scripts/_codegen.bat`** uses a local copy of the manifest instead of requiring edits to the
  tracked `nhllegacy_manifest.toml`; `*.patch` files keep LF line endings (`.gitattributes`).
- **`docs/current-status.md` rewritten for 1.0.0.** It still described the original developer's
  June setup (drive `E:` paths, Vulkan behind `NHL_VK_BACKEND=1`, read-back mode "full", release
  v0.1.0, jersey numbers and lighting "open"). It now lists the current renderer, SDK patches,
  runtime defaults and their overrides, what works, the known problems, and how to build, and points
  to `ROADMAP.md` and this changelog for detail.
- **`docs/vulkan-migration-plan.md` marked historical**, with a table of how each item turned out:
  the move to Vulkan is done, the equipment normal-map fix shipped, the reflection fix was reverted,
  jersey numbers work, no lighting defect has been seen. `ROADMAP.md` marks the jersey-number and
  lighting items and the "docs contradict each other" quick win as settled.

### Fixed

- **Garbled UI text in builds made from source.** The recompiled game code is now compiled with
  `-fno-strict-aliasing -ffp-model=strict`, as the SDK builds itself; without them every string
  rendered with the wrong letters.
- **The intro EA logo flashed** in builds made from source. An SDK "re-copy until stable" upload loop
  was removed; the logo is clean, as in the release.
- **Our engine file ran ~30% slower than the release's.** A shared-memory fix threw away the
  "already uploaded" marks for nearly all game data every frame; it now refreshes only memory that
  changed (V-Sync-off median 49.9–53.3 → 68.9 fps, release 63.0–71.7).
- **Frequent drops to 30 fps with V-Sync on.** The 60 Hz pacing slept in 1 ms steps that Windows
  rounded to ~15.6 ms; the timer request fixes it.
- **Heavy scenes dropping well below 60.** The read-back waits were the limit, not the processor;
  see **Changed**.
- `amd_fidelityfx_vk.dll` is copied next to `nhllegacy.exe` after each build.

### Known issues

- The heaviest scenes (goal celebrations, crowd shots) can still dip to about 40 fps with V-Sync on.
  The remaining waits are almost all one image reused several times per frame.
- The replay transition (spinning EA logo) shows striped corruption, as in the release.
- Audio blips during play and a wrong menu scroll sound, as in the release.
- With V-Sync off (`NHL_VK_NO_VSYNC=1`, for measuring only) two clear goals did not count and a puck
  passed through the side of the net. Not seen with V-Sync on.
- Controller rumble reports success as failure in the SDK's SDL input driver.
- Keyboard-only play is not set up. The tutorial and long modes (Be A Pro, GM, playoffs) are untested.

## [0.6.0] - 2026-07-21 — Base: puckhead73/nhl-legacy-recomp v0.6.0

The upstream release this fork was created from (commit `0852183`). Nothing in it was changed by the
fork; see the upstream project for its history.

[Unreleased]: https://github.com/mlametta/sticktoss/compare/v1.1.1...HEAD
[1.1.1]: https://github.com/mlametta/sticktoss/compare/v1.1.0...v1.1.1
[1.1.0]: https://github.com/mlametta/sticktoss/compare/v1.0.0...v1.1.0
[1.0.0]: https://github.com/mlametta/sticktoss/compare/v0.6.0...v1.0.0
[0.6.0]: https://github.com/puckhead73/nhl-legacy-recomp/releases/tag/v0.6.0
