# sticktoss — notes for Claude

sticktoss is a fork of `puckhead73/nhl-legacy-recomp`: a static recompilation of NHL Legacy (Xbox 360)
into a native Windows game, built on the ReXGlue SDK (Xenia-derived runtime) with the SDK's Vulkan
"fsi" renderer. The repo holds no game content.

- Remotes: `origin` = `mlametta/sticktoss` (ours), `upstream` = `puckhead73/nhl-legacy-recomp` (read-only).
- Branches: `master` = working branch (new work goes under **[Unreleased]** in `CHANGELOG.md`);
  `1.0.0` = frozen known-good build; `build/portable-toolchain-and-fixes` = superseded, keep.
- Tags: `v1.0.0` (first fork release, 2026-12-05), `v1.1.0` (2026-12-22), `v1.1.1` (2026-12-25). Upstream tags `v0.1.0`–`v0.6.0` are theirs.
- Versioning: SemVer as written at the top of `CHANGELOG.md` (Added/Changed → minor, fixes only →
  patch, user action needed → major).

Where things are documented (read these before re-deriving anything):
- `docs/current-status.md` — the short "what is current" page (renderer, SDK patches, defaults).
- `ROADMAP.md` — status table, every test session with measurements, build notes, gap list, plan.
- `CHANGELOG.md` — what changed since upstream v0.6.0.
- `DEV-README.md` — layout and the upstream developer's build/release notes (some paths are theirs).
- Most other files in `docs/` are renderer history from the original developer; where they disagree
  with `current-status.md` / `ROADMAP.md`, those two win.

## Repository rules

- Personal working preferences and machine-specific paths live in `CLAUDE.local.md` (git-ignored).
  Read it if it exists.
- Commit or push only when asked. Nothing goes to `upstream`. No PRs unless asked.
- Never commit: game assets, `default.xex`, `generated/`, `out/`, anything under `dist/`, or the two
  files that show as modified purely from line endings: `scripts/_build_vkffx_incr.bat` and
  `scripts/_c5renderdoc.ps1`.
- `dist/` is git-ignored local output (play folders, installers, local-only patches). It has its own
  notes in `dist/CLAUDE.md` when present; nothing from it goes to master or GitHub.
- Commit messages: conventional style (`fix(sdk): …`, `docs: …`, `perf: …`), ending with the
  attribution line the session asks for.

## Build (portable toolchain, no Visual Studio)

- Toolchain: `scripts\setup_toolchain.ps1` put LLVM 22.1.8, CMake 3.31.11, Ninja 1.13.2, Python
  3.12.10 and the MSVC CRT + Windows SDK (via xwin) into one folder. Portable mode is switched on
  by the git-ignored `scripts\_env.local.bat`, which points at that folder.
- SDK: `scripts\setup_sdk.ps1` fetches the ReXGlue SDK into `third_party/rexglue-sdk` at pin
  `bd9b519` and applies eleven patches in order:
  1. `sdk/rexglue-vulkan-nhl-legacy-bd9b519.patch` (title fixes: signed BC5 normal maps, jersey font, resolve read-back and 3 MB gate, GPU selection, shadows);
  2. `sdk/rexglue-codegen-bcctr-tail-fix.patch`;
  3. `sdk/rexglue-vp6-bridge-delta.patch` (movie bridge hook, shared-memory fixes with the dirty-block page refresh, "safe fast" read-back, SDL3 rumble fix);
  4. `sdk/rexglue-codegen-vpkus-alias-fix.patch` (upstream 6319e236: saturating pack codegen fix that made the VP6 movies decode correctly; needs a codegen re-run);
  5–7. `sdk/rexglue-idle-cpu-fixes.patch`, `rexglue-xma-kick-wait-fix.patch`, `rexglue-sdl-guide-mapping-fix.patch` (upstream PR #20 by TannerHollis);
  8. `sdk/rexglue-readback-skip-multi.patch` (rule-based read-back skip, default on via `src/nhllegacy_app.h`);
  9. `sdk/rexglue-xma-damaged-packet.patch` (sound decoder drops damaged packets instead of looping; split XMA1 headers);
  10. `sdk/rexglue-sync-recheck.patch` (late texture writes, player poses included, are loaded again; vertex buffers re-checked; shader storage flush; off switches `NHL_VK_TEX_RECHECK=0`, `NHL_VK_VTX_RECHECK=0`);
  11. `sdk/rexglue-readback-one-off.patch` (one-off pictures above the 3 MB gate, like a created player's photo, are read back; `NHL_VK_RB_ONEOFF=0` turns it off).
  Patches 5–11 are runtime-only: SDK rebuild, no codegen. When the patch list changes, reset the SDK
  tree first (`git -C third_party\rexglue-sdk checkout -- .`). The script can't stack new patches
  onto an already-patched tree.
  Then `scripts\_ffx_sdk_configure.bat` + `_ffx_sdk_build_install.bat`.
- Codegen: `scripts\_codegen.bat` (uses the git-ignored `nhllegacy_manifest.local.toml`; leave the
  tracked manifest alone) writes ~181 files to `generated/`.
- Game builds (all from the repo root):
  - dev: `scripts\_game_ffx_build.bat` → `out\build\win-amd64-vk-ffx`
  - optimized: `scripts\_build_vk_opt.bat configure`, then build → `out\build\win-amd64-vk-opt`
  - PGO: `_build_vk_pgogen.bat` → play → `llvm-profdata merge -output=pgo/nhllegacy.profdata *.profraw` → `_build_vk_pgo.bat` → `out\build\win-amd64-vk-pgo` (the build we play and ship)
  A PGO rebuild after a small source change takes a few minutes. Run long builds in the background.
- Never use `-march=native` (it once emitted AMD-only instructions); the builds use `x86-64-v3`.
- The recompiled code must be built with `-fno-strict-aliasing -ffp-model=strict`; without them all UI
  text is garbled.
- `amd_fidelityfx_vk.dll` must sit next to `nhllegacy.exe` (else `0xC0000135`).
- Quit the game with **F1 overlay → Exit Game**. Closing the window kills it at once (skips saving new
  shaders and the PGO profile).

## Engine knowledge worth keeping

- **Recompiled game code**: `generated/default/nhllegacy_recomp.*.cpp`, one `DEFINE_REX_FUNC(sub_XXXXXXXX)`
  per guest function (comments show the PowerPC instructions). The functions are weak: a strong
  `extern "C" REX_FUNC(sub_X) { … }` in our own source replaces one, and `REX_EXTERN(__imp__sub_X)`
  lets the override call the original. Guest memory: `REX_LOAD_U8/U32`, registers via `ctx.rN`.
- For searching strings/code, keep a decompressed copy of the game image (`default.bin`, base
  address 0x82000000, big-endian PowerPC); its location is in `CLAUDE.local.md`.
- A call to a function the recompiler never registered aborts the game; over 300 were added by hand in
  `nhllegacy_functions.toml`. Untested modes (tutorial, season, Be A Pro, GM) may hit more.
- Game files: `.big` archives are overridden by loose files in `game\_compiled\` (the port loads the
  loose tree first). Launch with `NHL_LOOSE_PROBE=1` to log loose-folder hits. Failed file opens show
  in the game log as `NtCreateFile FAILED path=…`. Logs are in the play folder's `logs\`.
- Runtime defaults (set in `src/nhllegacy_app.h`; table in `docs/current-status.md`):
  - 60 Hz pacing on (the game's timing needs it). `NHL_VK_NO_VSYNC=1` is for measuring only; two goals didn't count with it off.
  - 1 ms Windows timer. `NHL_TIMER_1MS=0` turns it off.
  - "safe fast" resolve read-back with the 3 MB gate. `NHL_VK_READBACK_MODE` and `NHL_VK_READBACK_MAX_LEN` override it.
  - 16-frame audio queue.
  - Supersampling capped at 2× (equipment goes black above that).
- Performance history (VERIFIED, see ROADMAP/CHANGELOG):
  - The ~30% gap against the release was our runtime resetting page validity every frame. It now refreshes only dirty blocks.
  - V-Sync-on drops to 30 came from ~15.6 ms sleep granularity; the 1 ms timer fixes that.
  - Heavy-scene drops came from read-back waits; "safe fast" fixes most of them.
  - 1.0.0 measures a 59.1 fps median, with 60% of gameplay seconds at 60. Replays and cutscenes run at 30 by design.
  - The dips to ~40 fps (read-back target 0x1A6E9000 and two others, reused 3–4× per frame) are fixed by the rule-based read-back skip, default on since 2026-12-11: 60 fps median, 72% at 60. Tested in exhibition games only; Be a Pro and other modes still need a check. `NHL_VK_RB_SKIP_MULTI=0` turns it off.
- Diagnostics: `NHL_VK_RB_LOG=1` (read-back summary), `NHL_VK_RB_SKIP`, `NHL_VK_RB_FAST_UNSAFE=1`, the
  `[nhl-vk-fps]` log line each second, `[nhl-rb-skip] rule skip: dest=…` (each target the rule skips).
- Stutter that follows controller input has come from PC state after long uptime (controller
  drivers), not the game: a reboot fixed it. Ask about uptime before deep-diving a stutter report.
- Movies: since the vpkuwus/vpkuhus codegen fix (patch 4, 2026-12-09) the recompiled VP6 decoder is correct. The ffmpeg bridge (`src/vp6_bridge.cpp`, default ON in code) is retired: launchers set `NHL_VP6_BRIDGE=0`.
- The overlay's Lighting / Color Grade section does nothing in from-source builds. Its SDK pass exists
  only in the original v0.6.0 release runtime.

## State as of 2026-12-25

- 1.1.1 is released: two SDK patches (9 and 10): sound no longer goes silent on damaged packets, and
  textures or shapes changed at the wrong moment are loaded again.
- 1.1.0 is released: read-back skip on by default, movies fixed, PR #20 fixes, sound blips fixed
  (`src/xma_blip_fix.cpp`; don't copy rexglue PR 738 instead, see its issue 771).
- Known issues and the gap list: CHANGELOG 1.1.0 "Known issues" and ROADMAP sections 3–4. In short:
  - V-Sync-off puck oddities;
  - long modes untested;
  - the game is killed on quit (no clean shutdown).
