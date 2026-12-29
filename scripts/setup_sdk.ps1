# Fetch + pin + patch the ReXGlue SDK this port builds against, and fetch the
# vendored third-party deps (plume / XenosRecomp). Idempotent - re-run to repair.
#
# The SDK is public (https://github.com/rexglue/rexglue-sdk, BSD-3). This project
# pins the exact commit the port was developed against and applies the title-
# specific patch (sdk/rexglue-vulkan-nhl-legacy-bd9b519.patch): Vulkan texture/
# translator fixes (signed BC5 normals, cube sanitizer, exp_adjust), the
# NHL_VK_READBACK_MODE perf override, and the prebuilt-FidelityFX import path.
#
# Usage:  pwsh scripts/setup_sdk.ps1   (or powershell -File scripts/setup_sdk.ps1)
#   -SdkDir <path>   where to put the SDK source (default third_party/rexglue-sdk)
param(
    [string]$SdkDir = "",
    [string]$Pin = "bd9b51918faa71f962fa38af6d5f744af9aba2ce"
)
$ErrorActionPreference = "Stop"

$repo = Split-Path -Parent $PSScriptRoot
if (-not $SdkDir) { $SdkDir = Join-Path $repo "third_party\rexglue-sdk" }
$patch = Join-Path $repo "sdk\rexglue-vulkan-nhl-legacy-bd9b519.patch"

# Run git quietly and return its exit code. Windows PowerShell 5.1 turns a native
# command's stderr into a terminating error when $ErrorActionPreference is "Stop"
# (which aborted the patch checks below before they could report anything), so
# relax it just for these probe calls.
# (Plain function using $args, not param(): an advanced function would try to
# bind git flags such as -e as PowerShell common parameters.)
function Invoke-GitQuiet {
    $old = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try { & git @args 2>&1 | Out-Null; return $LASTEXITCODE }
    finally { $ErrorActionPreference = $old }
}

# 1. Clone / pin the SDK.
if (-not (Test-Path (Join-Path $SdkDir ".git"))) {
    Write-Host "[sdk] cloning rexglue-sdk -> $SdkDir"
    git clone --recursive https://github.com/rexglue/rexglue-sdk $SdkDir
    if ($LASTEXITCODE -ne 0) { throw "git clone failed" }
}
# The pin is no longer reachable from any upstream branch or tag (the default
# branch moved on to v0.11+), so a plain clone does not contain it. GitHub still
# serves the commit by SHA, so fetch it explicitly when it is missing.
if ((Invoke-GitQuiet -C $SdkDir cat-file -e "$Pin^{commit}") -ne 0) {
    Write-Host "[sdk] fetching pinned commit $Pin by SHA"
    git -C $SdkDir fetch origin $Pin
    if ($LASTEXITCODE -ne 0) { throw "git fetch of pinned commit $Pin failed" }
}
Write-Host "[sdk] pinning $Pin"
git -C $SdkDir checkout $Pin
if ($LASTEXITCODE -ne 0) { throw "git checkout $Pin failed" }
git -C $SdkDir submodule update --init --recursive
if ($LASTEXITCODE -ne 0) { throw "git submodule update failed" }

# 2. Apply the pinned patches in order (skip each if already applied).
#    - the title patch (Vulkan/texture/readback fixes)
#    - upstream codegen cherry-picks that postdate the pin (e.g. the conditional
#      bcctr tail-recovery fix, upstream 10cf1ad - a conditional bnectr/beqctr
#      used to end the block and silently drop the rest of the function)
#    - the VP6 movie-bridge delta: NHL_VP6_LAST_OPEN in NtCreateFile (read by
#      src/vp6_bridge.cpp), the shared-memory race fixes, a TRANSFER_DST usage
#      flag for row-padded movie textures, and the NHL_VP6_TAP debug log. This
#      is rexglue-vp6-sharedmem-fixes.patch re-expressed on top of the title
#      patch (the old file overlaps the title patch and cannot be applied after it).
# Patches are applied from an LF-normalized copy: with core.autocrlf=true a
# checkout gives them CRLF line endings and git apply then rejects every hunk.
$patches = @(
    $patch,
    (Join-Path $repo "sdk\rexglue-codegen-bcctr-tail-fix.patch"),
    (Join-Path $repo "sdk\rexglue-vp6-bridge-delta.patch"),
    # Upstream codegen fix 6319e236 (v0.10.1): vpkuwus/vpkuhus wrote into vD while
    # still reading vA/vB when they alias. Hits the VP6 decoder (sub_827C2848).
    # Needs a codegen re-run (scripts\_codegen.bat) after the SDK rebuild.
    (Join-Path $repo "sdk\rexglue-codegen-vpkus-alias-fix.patch"),
    # From upstream PR puckhead73/nhl-legacy-recomp#20 (TannerHollis): the timer
    # queue blocks instead of spinning and release builds skip a register-info
    # lookup per register write; an XMA kick wait can no longer hang; Share /
    # touchpad buttons are no longer mapped to Guide (which opened the overlay).
    (Join-Path $repo "sdk\rexglue-idle-cpu-fixes.patch"),
    (Join-Path $repo "sdk\rexglue-xma-kick-wait-fix.patch"),
    (Join-Path $repo "sdk\rexglue-sdl-guide-mapping-fix.patch"),
    # NHL_VK_RB_SKIP_MULTI=1 (off by default): skip the CPU readback for targets resolved
    # 2+ times per frame (blur/bloom scratch targets), wherever they sit in memory.
    (Join-Path $repo "sdk\rexglue-readback-skip-multi.patch"),
    # The XMA decoder never steps back inside a packet: a damaged one (the game now and
    # then passes a wrongly cut piece of its crowd stream) sent it round in circles, which
    # silenced every sound. Also upstream 7098dd81: XMA1 frame headers split over two packets.
    (Join-Path $repo "sdk\rexglue-xma-damaged-packet.patch"),
    # Backports of upstream cf75b896 + 7e31d553 (vertex buffers rewritten in place),
    # 36cd208e + b9211fe9 (textures written between upload and watch) and cdc0d042
    # (the shader storage writer flushes when asked, not at the next new shader).
    (Join-Path $repo "sdk\rexglue-sync-recheck.patch"),
    # Large resolves above the 3 MB gate are read back when they are one-off (the photo of a
    # created player); only the constantly rewritten framebuffers are skipped.
    (Join-Path $repo "sdk\rexglue-readback-one-off.patch")
)
$lfDir = Join-Path $repo "out\sdk-patches-lf"
New-Item -ItemType Directory -Force $lfDir | Out-Null
$lfPatches = foreach ($src in $patches) {
    $p = Join-Path $lfDir (Split-Path -Leaf $src)
    $text = [System.IO.File]::ReadAllText($src) -replace "`r`n", "`n"
    [System.IO.File]::WriteAllText($p, $text, (New-Object System.Text.UTF8Encoding($false)))
    $p
}
# Whole-stack check first: build "pin + every patch in order" in a scratch git
# index and compare the working tree against it. A per-patch reverse check
# cannot do this once a later patch edits lines next to an earlier patch's
# hunks (the delta patch's readback changes sit inside the title patch's
# resolve-readback code), so it would report a correctly patched tree as
# "modified".
$stackIndex = Join-Path $lfDir "stack-check.index"
Remove-Item -Force $stackIndex -ErrorAction SilentlyContinue
$prevIndex = $env:GIT_INDEX_FILE
$env:GIT_INDEX_FILE = $stackIndex
$stackOk = (Invoke-GitQuiet -C $SdkDir read-tree $Pin) -eq 0
foreach ($p in $lfPatches) {
    if ($stackOk) { $stackOk = (Invoke-GitQuiet -C $SdkDir apply --cached $p) -eq 0 }
}
if ($stackOk) { $stackOk = (Invoke-GitQuiet -C $SdkDir diff --quiet --ignore-submodules) -eq 0 }
if ($null -eq $prevIndex) { Remove-Item Env:GIT_INDEX_FILE } else { $env:GIT_INDEX_FILE = $prevIndex }
Remove-Item -Force $stackIndex -ErrorAction SilentlyContinue
if ($stackOk) {
    Write-Host "[sdk] all $($lfPatches.Count) patches already applied - OK"
    $lfPatches = @()
}
foreach ($p in $lfPatches) {
    $pname = Split-Path -Leaf $p
    if ((Invoke-GitQuiet -C $SdkDir apply --check $p) -eq 0) {
        git -C $SdkDir apply $p
        if ($LASTEXITCODE -ne 0) { throw "$pname apply failed" }
        Write-Host "[sdk] $pname applied"
    } elseif ((Invoke-GitQuiet -C $SdkDir apply --check --reverse --ignore-whitespace $p) -eq 0) {
        Write-Host "[sdk] $pname already applied - OK"
    } else {
        throw "[sdk] $pname does not apply (tree modified?). Reset with: git -C `"$SdkDir`" checkout -- . ; then re-run."
    }
}

# 3. Materialize git symlinks that Windows git checks out as plain text files.
#    libmspack's cabextract/mspack/*.{c,h} are symlinks to ../../libmspack/mspack;
#    without this the SDK build fails compiling "files" that contain only a path
#    (this is also what the original dev tree's unexplained submodule "-dirty"
#    state was). Idempotent: already-materialized files have no 120000 ls-files
#    entry content mismatch worth guarding - we just rewrite from the target.
foreach ($sub in @("thirdparty\libmspack", "thirdparty\o1heap")) {
    $subPath = Join-Path $SdkDir $sub
    $links = git -C $subPath ls-files -s | Where-Object { $_ -match '^120000' } |
             ForEach-Object { ($_ -split "`t")[1] }
    foreach ($rel in $links) {
        $file = Join-Path $subPath $rel
        $content = (Get-Content -Raw $file -ErrorAction SilentlyContinue)
        if ($null -eq $content -or $content.Length -gt 260 -or $content -match "`n.*`n") { continue }  # already materialized
        $target = Join-Path (Split-Path -Parent $file) $content.Trim()
        if (Test-Path $target) {
            Copy-Item -Force $target $file
            Write-Host "[sdk] materialized symlink $sub\$rel"
        }
    }
}

# 4. Vendored high-cut deps (required unconditionally by CMakeLists for now).
& (Join-Path $repo "tools\fetch_thirdparty.ps1")

Write-Host ""
Write-Host "SDK ready at $SdkDir (commit $Pin + title patch)."
Write-Host "Next: scripts\_ffx_sdk_configure.bat  (see BOOTSTRAP.md for the full order)"
