# Current status — sticktoss 1.1.1

**Updated 2026-12-25**, for the **1.1.1** release of the fork (tag `v1.1.1` on `master`, which also
takes new work; `1.0.0` is the frozen first release). This page is the short "what is current" snapshot. The detail lives in:

- [`../ROADMAP.md`](../ROADMAP.md) — status review, every test session with its measurements, open
  problems and the plan toward fully stable play.
- [`../CHANGELOG.md`](../CHANGELOG.md) — what changed in each version since the upstream v0.6.0 base.

Older design docs in `docs/` (including the
[Vulkan migration plan](vulkan-migration-plan.md)) are historical context for how the port got
here. Where they disagree with this page, this page and the ROADMAP win.

## The renderer

- **Backend:** the SDK's own Vulkan renderer, subclassed by the game in
  [`renderer/core/nhl_vk_backend.cpp`](../renderer/core/nhl_vk_backend.cpp) /
  [`nhl_graphics_system.cpp`](../renderer/core/nhl_graphics_system.cpp). It is the **default**;
  no environment variable is needed. `NHL_VK_BACKEND_OFF=1` falls back to the old D3D12 path, which
  draws the in-game 3D scene black and only exists for GPUs without fragment-shader interlock.
- **Render-target path:** `fsi` (`Path::kPixelShaderInterlock`, the per-tile EDRAM equivalent),
  the default. Other values (`rov`, `rtv`) fall through to host render targets and draw the 3D scene
  black. The GPU must support `VK_EXT_fragment_shader_interlock` (an RTX 2070 does).
- **ReXGlue SDK:** built from source by the project at `third_party/rexglue-sdk`, pinned to
  `bd9b519`, with eleven patches applied in order by
  [`../scripts/setup_sdk.ps1`](../scripts/setup_sdk.ps1):
  1. [`../sdk/rexglue-vulkan-nhl-legacy-bd9b519.patch`](../sdk/rexglue-vulkan-nhl-legacy-bd9b519.patch)
     — title fixes: signed BC5/DXN equipment normal maps, jersey font (`exp_adjust` word 3), the
     resolve read-back path and its 3 MB size gate, GPU selection, shadow filtering.
  2. [`../sdk/rexglue-codegen-bcctr-tail-fix.patch`](../sdk/rexglue-codegen-bcctr-tail-fix.patch)
     — an upstream recompiler fix newer than the pin.
  3. [`../sdk/rexglue-vp6-bridge-delta.patch`](../sdk/rexglue-vp6-bridge-delta.patch) — the movie
     bridge's file-open hook, the shared-memory race fixes with the dirty-block page refresh, and the
     "safe fast" resolve read-back.
  4. [`../sdk/rexglue-codegen-vpkus-alias-fix.patch`](../sdk/rexglue-codegen-vpkus-alias-fix.patch)
     — upstream recompiler fix (v0.10.1): the saturating pack instructions wrote their result over a
     source register; it broke the VP6 movie decoder. With it the game decodes its movies itself and
     the ffmpeg bridge is no longer needed (`NHL_VP6_BRIDGE=0`).
  5. [`../sdk/rexglue-idle-cpu-fixes.patch`](../sdk/rexglue-idle-cpu-fixes.patch),
  6. [`../sdk/rexglue-xma-kick-wait-fix.patch`](../sdk/rexglue-xma-kick-wait-fix.patch),
  7. [`../sdk/rexglue-sdl-guide-mapping-fix.patch`](../sdk/rexglue-sdl-guide-mapping-fix.patch)
     — from upstream PR #20 (TannerHollis): the timer queue sleeps instead of spinning, no register
     lookup per write in release builds, a time limit on the XMA kick wait, and Share/touchpad no
     longer mapped to Guide.
  8. [`../sdk/rexglue-readback-skip-multi.patch`](../sdk/rexglue-readback-skip-multi.patch) — the
     rule-based read-back skip (pictures resolved 2+ times per frame).
  9. [`../sdk/rexglue-xma-damaged-packet.patch`](../sdk/rexglue-xma-damaged-packet.patch) — the sound
     decoder drops damaged packets instead of looping on them (which silenced the game), and reads
     XMA1 frame headers that are split over two packets.
  10. [`../sdk/rexglue-sync-recheck.patch`](../sdk/rexglue-sync-recheck.patch) — textures (player
      poses included) and shapes changed at the wrong moment are loaded again; new shaders are saved
      without waiting for the next one. Backports of upstream rexglue-sdk fixes.
  11. [`../sdk/rexglue-readback-one-off.patch`](../sdk/rexglue-readback-one-off.patch) — pictures above
      the 3 MB gate are read back when they are one-off (the photo of a created player).

  Patches 5–11 don't touch the recompiler, so adding them needs an SDK rebuild but no codegen run.
  `setup_sdk.ps1` cannot add patches on top of a partly patched tree. Reset it first with
  `git -C third_party\rexglue-sdk checkout -- .`, then run the script again.

## Runtime defaults that matter (set in `src/nhllegacy_app.h`)

| Setting | Default | Why | Override |
|---|---|---|---|
| 60 Hz pacing ("V-Sync") | on | The game's timing expects the console's 60 Hz tick. This is the emulated guest vblank, not the monitor; frames are shown immediately. | `NHL_VK_NO_VSYNC=1` (measuring only) |
| Windows timer | 1 ms | The 60 Hz pacing sleeps in 1 ms steps that Windows otherwise rounds to ~15.6 ms. | `NHL_TIMER_1MS=0` |
| Resolve read-back | `fast` ("safe fast") + 3 MB size gate | Equipment images are built on the GPU and read back; steady targets use the previous frame's copy, everything else waits. Above 3 MB only one-off pictures (the photo of a created player) are read back. | `NHL_VK_READBACK_MODE=full\|fast\|some\|none`, `NHL_VK_READBACK_MAX_LEN`, `NHL_VK_RB_ONEOFF=0` |
| Read-back skip | on: no CPU copy for pictures resolved 2+ times per frame | Those blur/bloom pictures are never read by the game's CPU code. Copying them made the GPU stall (the ~40 fps dips). Full exhibition game 2026-12-11: no visual issues, 72% of gameplay seconds at 60. Other modes not tested yet. | `NHL_VK_RB_SKIP_MULTI=0` |
| Sound blip fix | on | The SDK reported an untouched decoder buffer as full, so ~35 ms of an earlier sound was played first (`src/xma_blip_fix.cpp`). | `NHL_XMA_BLIP_FIX=0` |
| Audio queue | 16 frames | Rides through frame-pacing hitches. | `NHL_AUDIO_MAXQFRAMES` |
| Internal resolution | 1280×720 (integer scale up to 2×) | The 360's native resolution; above 2× equipment goes black. | overlay / `draw_resolution_scale_*` |

Diagnostics that cost nothing when off: `NHL_VK_RB_LOG=1` (read-back summary every 5 s),
`NHL_VK_RB_SKIP` (an extra address list, no longer needed), `NHL_VK_RB_FAST_UNSAFE=1`,
`NHL_VK_RTLOG=1`, and the `[nhl-vk-fps]` line the game logs every second. Opt-in experiments:
`NHL_SINGLE_PASS=1` (scene drawn once, loses 2× edge smoothing; untested in a full game) and
`NHL_VK_RT_PATH=fbo` (HUD bugs).

## What works (measured on an i7-9700 + RTX 2070, 165 Hz monitor)

- Builds from source on a clean PC with the portable toolchain; no Visual Studio needed.
- Full exhibition games start to finish, controller input, saves across restarts.
- Correct text, intro logo, equipment (helmets, goalie gear), jersey names and numbers, net
  transparency.
- **60 fps in live play with V-Sync on:** median 60 fps, 72% of gameplay seconds at 60. Replays
  and cutscenes run at exactly 30 by the game's own design. Game speed is real time.

## Known problems

Listed in the CHANGELOG's 1.1.0 **Known issues** and tracked in the ROADMAP. In short:

- ~~the heaviest scenes can dip to about 40 fps~~ fixed for exhibition games by the read-back skip
  (2026-12-11); other modes still to check, Be a Pro first
- ~~striped replay-transition logo (VP6 movie)~~ fixed 2026-12-09 by the codegen patch (seen in game)
- ~~audio blips and a wrong menu scroll sound~~ fixed 2026-12-22 (`src/xma_blip_fix.cpp`)
- ~~all sound going silent until the game was closed~~ fixed in 1.1.1 (`sdk/rexglue-xma-damaged-packet.patch`)
- odd puck and goal behaviour seen only with V-Sync off
- ~~rumble reported as failure~~ fixed on master (not yet felt in play)
- ~~Share/touchpad opens the overlay~~ fixed 2026-12-11 (PR #20 patch)
- tutorial and long modes untested (keyboard play is not a goal; the controller is the supported input)
- closing the window kills the game at once: quit with **F1 → Exit Game**
- the overlay's **Lighting / Color Grade** section does nothing in builds made from source: its SDK
  pass is only in the original v0.6.0 release's runtime, not in any public patch.

## Build & run

From the repo root, after `scripts\setup_toolchain.ps1` (once) and `scripts\setup_sdk.ps1`:

```
scripts\_ffx_sdk_configure.bat + _ffx_sdk_build_install.bat   # SDK -> third_party/rexglue-sdk/out/install/win-amd64-ffx
scripts\_codegen.bat                                           # recompiled game code -> generated/
scripts\_game_ffx_build.bat                                    # dev build      -> out/build/win-amd64-vk-ffx
scripts\_build_vk_opt.bat configure, then build                # optimized      -> out/build/win-amd64-vk-opt
scripts\_build_vk_pgogen.bat / _build_vk_pgo.bat               # profile-tuned  -> out/build/win-amd64-vk-pgo
```

The full order, with timings and gotchas, is in the ROADMAP under "First build on this PC" and
"PGO build on this PC". Run `nhllegacy.exe` with `--game_data_root <extracted game>` (and
optionally `--user_data_root` / `--cache_root` for saves and the shader cache).

## Release

The fork's releases are tagged `vX.Y.Z` (first: **v1.0.0**, latest: **v1.1.1**). The upstream project's packaging script,
[`../release/package.ps1`](../release/package.ps1), is unchanged and has not been used for a fork
release yet.
