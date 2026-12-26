# sticktoss — developer guide

Native PC port of NHL Legacy (Xbox 360) by static recompilation, built on the ReXGlue SDK (Xenia-derived runtime). A fork
of [puckhead73/nhl-legacy-recomp](https://github.com/puckhead73/nhl-legacy-recomp). The user-facing overview is in
[README.md](README.md); **[docs/current-status.md](docs/current-status.md) is the authoritative pointer to "what is
current"**, and [BOOTSTRAP.md](BOOTSTRAP.md) has the first build from a clean machine, step by step.

## Layout

- `nhllegacy_manifest.toml` / `nhllegacy_functions.toml` — ReXGlue codegen config +
  hand-curated scanner-missed function addresses (specific to the vanilla
  `default.xex`).
- `generated/` — recompiled C++ emitted by `rexglue codegen` (about 180 files; not tracked,
  regenerated from the manifest + XEX).
- `src/` — the host app: default settings (`nhllegacy_app.h`), loose-file mount, game function overrides, sound and movie
  fixes, diagnostics. `OnConfigurePaths` defaults `game_data_root` to an exe-relative `game/` dir so end-user installs
  launch with no arguments.
- `src/netplay/` — online play: the game's network calls (`netplay.cpp`), the line to the server and the other player
  (`link.cpp`), the *Online play* page in the overlay (`netplay_page.cpp`) and our own `log2f`, so two PCs compute the same.
  Off unless switched on in the overlay or with `NHL_NETPLAY=1`.
- `netplay-server/` — the server for online play (one Python file) with [setup steps](netplay-server/README.md) for Proxmox
  and Docker. Keep its files on Unix line endings (`.gitattributes` does).
- `renderer/`, `gpu/` — the Vulkan backend (`renderer/core/nhl_vk_backend.cpp`), the
  in-game overlay, and the (reference-only) high-cut plume hooks.
- `sdk/` — our patches for the ReXGlue SDK. [`scripts/setup_sdk.ps1`](scripts/setup_sdk.ps1) fetches the pinned SDK into
  `third_party/rexglue-sdk` (not tracked) and applies ten of them in order; what each does is in
  [docs/current-status.md](docs/current-status.md). `rexglue-vp6-sharedmem-fixes.patch` is kept for history only.
- `tools/packager/` — **nhl-legacy-builder**, the end-user CLI that turns a disc dump
  (raw `.iso` or extracted folder) into a ready-to-run install: validates
  `default.xex` by SHA-256 against the payload manifest, extracts the XDVDFS image,
  lays down the prebuilt port binaries, and unpacks the `.big` archives into a loose
  modding tree.
- `scripts/` — setup, build and diagnostic drivers. Run them **from the repo root**, e.g.
  `scripts\_game_ffx_build.bat`. Some old `_*.ps1` helpers still hold the original developer's paths.
- `tools/*.py` — RE/diagnostic Python (GPU trace analysis, guest stack annotation,
  `.cba` animation parsing, etc.).
- `release/package.ps1` — the original project's release pipeline (see [Packaging a release](#packaging-a-release)).

## Building

Two toolchains work; `scripts\_env.bat` picks one and every build script uses it:

- **Portable (what the fork is built with):** `scripts\setup_toolchain.ps1` puts LLVM 22.1.8, CMake, Ninja, Python and
  Microsoft's runtime + Windows SDK into one folder. No Visual Studio, no Vulkan SDK. It writes the git-ignored
  `scripts\_env.local.bat`, which switches this mode on.
- **Installed tools:** VS2022 Build Tools, LLVM/Clang 20+, CMake 3.25+, Ninja and the LunarG Vulkan SDK. Not tested since
  the fork moved to the portable route.

Once the toolchain, SDK source and FidelityFX DLL are in place ([BOOTSTRAP.md](BOOTSTRAP.md)):

```bat
:: from the repo root
scripts\_ffx_sdk_configure.bat       :: SDK -> third_party\rexglue-sdk\out\install\win-amd64-ffx
scripts\_ffx_sdk_build_install.bat   ::        (only again when the SDK patches change)
scripts\_codegen.bat                 :: default.xex -> generated\  (reads NHL_GAME_DIR)
scripts\_game_ffx_build.bat          :: dev build -> out\build\win-amd64-vk-ffx
```

Re-run codegen only when the manifest, the function list, the XEX or a *codegen* patch of the SDK changes. Use
`scripts\_codegen.bat`: it works on a git-ignored copy of the manifest, while the CMake target `nhllegacy_codegen` reads the
tracked one, which holds the original developer's paths.

`setup_sdk.ps1` can't add a new patch on top of an already patched tree. Reset it first with
`git -C third_party\rexglue-sdk checkout -- .`, then run the script again.

Run a build against a game folder:

```
out\build\win-amd64-vk-ffx\nhllegacy.exe --game_data_root "<install>\game"
```

`--user_data_root` and `--cache_root` keep saves and the shader cache out of `Documents`. The Vulkan `fsi` path is the
default; no environment variable is needed.

### Optimized and PGO builds

| Build | Commands | Output |
|---|---|---|
| Optimized | `scripts\_build_vk_opt.bat configure`, then without argument | `out\build\win-amd64-vk-opt` |
| PGO 1: instrumented | `scripts\_build_vk_pgogen.bat configure`, then without argument | `out\build\win-amd64-vk-pgogen` |
| PGO 2: profile | play a session, leave with **F1 → Exit Game**, then `llvm-profdata merge -output=pgo/nhllegacy.profdata *.profraw` | `pgo\nhllegacy.profdata` |
| PGO 3: final | `scripts\_build_vk_pgo.bat configure`, then without argument (also builds `nhl-legacy-builder`) | `out\build\win-amd64-vk-pgo` |

`configure` is only needed the first time or after flag changes. Re-capture the profile after any base/flag change.

- All are `Release`-based (`-O3 -DNDEBUG -march=x86-64-v3`; the optimized and final ones with ThinLTO and lld) and link the SDK's `Release`
  runtime, `rexruntime.dll`, built without Tracy and perf counters. The dev build is `RelWithDebInfo` and uses
  `rexruntimerd.dll`.
- Use a PORTABLE arch, **never `-march=native`**: on an AMD PC it emits SSE4a `EXTRQ`, which crashes on Intel
  (commit `49e6650`).
- The game must be compiled with `-fno-strict-aliasing -ffp-model=strict` (`CMakeLists.txt` does). Without them all menu
  text is garbled.
- On Intel hybrid CPUs the port pins itself to the P-cores at startup (`NHL_PIN_PCORES`, default on; `=0` turns it off).

## Packaging a release

The fork's versions are git tags (`v1.0.0`, `v1.1.0`, `v1.1.1`) with notes in the [CHANGELOG](CHANGELOG.md). **No download has
been published**, and the original packaging script is unchanged and has not been used for the fork:

```powershell
.\release\package.ps1 -Version 1.1.1 -Preset win-amd64-vk-pgo -NoFfmpeg -NoExtractor -TestInput "<extracted game folder>"
```

It packs the prebuilt dir as it is (build it first) into `out/release/nhl-legacy-recomp-<ver>.zip`: the builder CLI +
`payload/` (`nhllegacy.exe`, runtime DLLs incl. `amd_fidelityfx_vk.dll`, manifest) + notices. `-TestInput` unzips the
result and `verify`s a real dump against the pinned hash. Before using it for the fork:

- it needs a reference `assets/default.xex` (not tracked, copyrighted) to pin the hash;
- the `.big` extractor comes from the original developer's private `nhl-database-studio`. With `-NoExtractor` the installer
  can't create the loose-file tree;
- `ffmpeg.exe` is no longer needed since the movie decoder was fixed (1.1.0), but `release/README.payload.md`, which ends up in
  the zip as `README.txt`, still says so.

## End-user flow

```
nhl-legacy-builder install --iso "C:\dumps\NHL Legacy.iso" --out "C:\Games\NHL Legacy"
nhl-legacy-builder verify  --iso "C:\dumps\NHL Legacy.iso"   :: validate only
```

or double-click `nhl-legacy-builder.exe` for interactive prompts. The result is
`<out>\nhllegacy.exe` + `<out>\game\` — launches with no arguments.

## Gotchas

- **FFX DLL / `0xC0000135`** — `rexruntime` needs `amd_fidelityfx_vk.dll`. Both the port and the builder need it beside
  their exe or fail with `STATUS_DLL_NOT_FOUND`. `CMakeLists.txt` copies it next to the game after each link; `package.ps1`
  falls back to the SDK install's `bin/`.
- **Movies** — the game decodes them correctly since the codegen fix in 1.1.0. The old ffmpeg bridge (`src/vp6_bridge.cpp`)
  is still on by default in the code and takes over when it finds an `ffmpeg.exe`. Set `NHL_VP6_BRIDGE=0`.
- **Quitting** — use **F1 → Exit Game**. Closing the window ends the process at once, without writing the PGO profile.
- **Unregistered functions** — a call to a game function the recompiler never saw aborts the game. Add its address to
  `nhllegacy_functions.toml` and re-run codegen.
- **Wide entry point** — the packager must use `wmain`: rexruntime's
  `GetExecutablePath` calls `_get_wpgmptr`, which fail-fasts (`0xC0000409`) in
  narrow-CRT processes. See `tools/packager/src/main.cpp`.
- **Gated integration tests** — configure with `-DNHLLEGACY_TEST_ISO=<path>` /
  `-DNHLLEGACY_TEST_GAME_DIR=<path>` and run `ctest` in the build dir.
- The high-cut plume path (`gpu/hooks/`, `NHL_HIGHCUT*`) and the beta owned-D3D12
  takeover (`NHL_BACKEND=beta`) are **reference-only** — superseded by the Vulkan
  backend, kept for A/B correctness comparison.
