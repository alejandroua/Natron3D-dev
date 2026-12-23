# bootstrap-msys2.ps1 - one-shot MSYS2 toolchain setup for building Natron+Cycles.
# Idempotent: safe to re-run. Installs MSYS2 (winget), updates it, seeds gcc,
# registers a local pacman repo with archived mingw64 packages that MSYS2 no
# longer ships (needed by Natron/Cycles), stages legacy-DLL fixes, then runs the
# fork's 00-deps phase. Run from a normal PowerShell window. See ENVIRONMENT.md.
$ErrorActionPreference = 'Stop'

$ARCH_PKGS = @(
  'mingw-w64-x86_64-openimageio-3.1.15.0-3-any.pkg.tar.zst',
  'mingw-w64-x86_64-opencolorio-2.5.2-1-any.pkg.tar.zst',
  'mingw-w64-x86_64-embree-4.4.1-3-any.pkg.tar.zst',
  'mingw-w64-x86_64-openimagedenoise-2.3.3-5-any.pkg.tar.zst',
  'mingw-w64-x86_64-openpgl-0.7.0-1-any.pkg.tar.zst',
  'mingw-w64-x86_64-opensubdiv-3.7.0-1-any.pkg.tar.zst',
  'mingw-w64-x86_64-dcmtk-3.7.0-4-any.pkg.tar.zst',
  'mingw-w64-x86_64-ffmpeg-8.1.2-2-any.pkg.tar.zst'
)
$ARCH_REPO_URL = 'https://repo.msys2.org/mingw/mingw64'
$ARCHIVE_MANIFEST = Join-Path $PSScriptRoot 'msys2-mingw64-archive-packages.txt'
$MSYS = 'C:\msys64'
# MINGW64 login env: puts /mingw64/bin on PATH so gcc's cc1/etc. find their DLLs.
$env:MSYSTEM = 'MINGW64'

function Bash([string]$cmd) {
  & "$MSYS\usr\bin\bash.exe" -lc $cmd
  if ($LASTEXITCODE -ne 0) { throw "msys2 command failed: $cmd" }
}

# Probe: run a bash command, return $true on exit 0, never throw.
function Probe([string]$cmd) {
  $prev = $ErrorActionPreference
  $ErrorActionPreference = 'Continue'
  & "$MSYS\usr\bin\bash.exe" -lc $cmd 2>$null | Out-Null
  $rc = $LASTEXITCODE
  $ErrorActionPreference = $prev
  return ($rc -eq 0)
}

function ToPosix([string]$p) {
  return '/' + $p.Substring(0,1).ToLower() + $p.Substring(2).Replace('\','/')
}

# ---- 1. install MSYS2 ----
if (Test-Path "$MSYS\usr\bin\bash.exe") {
  Write-Host '>> MSYS2 already installed'
} else {
  Write-Host '>> installing MSYS2 via winget'
  winget install --id MSYS2.MSYS2 --accept-source-agreements --accept-package-agreements --silent
  if (-not (Test-Path "$MSYS\usr\bin\bash.exe")) { throw 'MSYS2 install failed' }
}

# ---- 2. full update (two-stage; core runtime first) ----
# On the first run the stage-1 core upgrade terminates the running MSYS2 shell
# (expected); tolerate it and let stage 2 finish in a fresh shell.
Write-Host '>> pacman -Syuu (stage 1: core runtime)'
try { Bash 'pacman -Syuu --noconfirm' 2>$null } catch { Write-Host '   (shell closed by core upgrade - expected on first run)' }
Write-Host '>> pacman -Su (stage 2: rest)'
try { Bash 'pacman -Su --noconfirm' 2>$null } catch { Write-Host '   (ignored)' }
Bash 'rm -f /var/lib/pacman/db.lck'

# ---- 3. MSYS tools (git: build phases; patch: CImg fetch) ----
# All MINGW64 packages (gcc/cmake/clang/fmt/...) come from the pinned archive
# repo below, not from the retired live MINGW64 repo.
Write-Host '>> installing MSYS git + patch'
Bash 'pacman -S --needed --noconfirm git patch'

# ---- 4. local repo with archived mingw64 packages ----
# MSYS2 is retiring the MINGW64 environment (announced 2026-03-15; by 2026-12-21 the
# live mingw64.db lists only ~574 packages instead of ~4000). Reconstruct the
# known-good 2026-10 MINGW64 dependency closure from archived package files kept on
# repo.msys2.org:
#   - $ARCH_PKGS: the 8 pinned packages (OIIO 3.1.15, OCIO 2.5.2, ffmpeg 8.1.2, ...)
#   - msys2-mingw64-archive-packages.txt: the complete pinned MINGW64 closure
#     (every mingw-w64-x86_64 package installed on the known-good 2026-10 host,
#     260 files, plus seexpr needed by 00-deps)
$pkgDir = "$MSYS\local-archpkgs"
New-Item -ItemType Directory -Force -Path $pkgDir | Out-Null
if (-not (Test-Path $ARCHIVE_MANIFEST)) { throw "missing $ARCHIVE_MANIFEST" }
$archiveFiles = @(Get-Content $ARCHIVE_MANIFEST | Where-Object { $_.Trim() -and -not $_.Trim().StartsWith('#') } | ForEach-Object { $_.Trim() })
$repoFiles = (@($ARCH_PKGS) + $archiveFiles) | Select-Object -Unique
foreach ($p in $repoFiles) {
  $dst = Join-Path $pkgDir $p
  if (-not (Test-Path $dst)) {
    Write-Host ">> downloading $p"
    Invoke-WebRequest -Uri "$ARCH_REPO_URL/$([uri]::EscapeDataString($p))" -OutFile $dst -UserAgent 'opencode'
  }
}
Write-Host ">> registering local pacman repo [natron-arch] ($($repoFiles.Count) curated packages)"
$repoAddList = ($repoFiles | ForEach-Object { "/c/msys64/local-archpkgs/$_" }) -join ' '
$addRepoSh = @'
#!/bin/bash
set -e
cd /c/msys64/local-archpkgs
rm -f natron-arch.db natron-arch.db.tar.gz natron-arch.db.sig natron-arch.files natron-arch.files.tar.gz natron-arch.files.sig
repo-add -q natron-arch.db.tar.gz __REPO_FILES__
if ! grep -q natron-arch /etc/pacman.conf; then
  cp /etc/pacman.conf /etc/pacman.conf.bak
  awk '
    /^\[mingw64\]/ && !done {
      print "[natron-arch]";
      print "Server = file:///c/msys64/local-archpkgs";
      print "SigLevel = Never";
      print "";
      done = 1;
    }
    { print }
  ' /etc/pacman.conf.bak > /etc/pacman.conf
fi
# Live MINGW64 repos now carry newer, incompatible builds (e.g. libgcc
# 16.2.0-8 vs the pinned closure's 16.2.0-7), so disable them: pacman must
# resolve only against [natron-arch] (plus [msys] for core MSYS tools).
awk '
  /^\[/ {
    if ($0 ~ /^\[(mingw32|mingw64|ucrt64|clang64|clangarm64)\]/) {
      print "# disabled by natron bootstrap (pinned archive): " $0;
      skip = 1;
      next;
    }
    skip = 0;
    print;
    next;
  }
  { if (skip) print "#" $0; else print }
' /etc/pacman.conf > /etc/pacman.conf.tmp && mv /etc/pacman.conf.tmp /etc/pacman.conf
pacman -Sy
'@
$addRepoSh = $addRepoSh.Replace('__REPO_FILES__', $repoAddList)
$tmpSh = "$MSYS\var\tmp\addrepo-bootstrap.sh"
New-Item -ItemType Directory -Force -Path "$MSYS\var\tmp" | Out-Null
[System.IO.File]::WriteAllText($tmpSh, ($addRepoSh -replace "`r`n", "`n"))
Bash 'bash /c/msys64/var/tmp/addrepo-bootstrap.sh'
# Install the complete pinned closure (every package in [natron-arch]) so the
# MINGW64 toolchain matches the manifest exactly; 00-deps then becomes a no-op.
$natronList = @(& "$MSYS\usr\bin\bash.exe" -lc 'pacman -Sl natron-arch' 2>&1)
if ($LASTEXITCODE -ne 0 -or $natronList.Count -eq 0) { throw 'cannot list [natron-arch] packages' }
$archNames = @($natronList | ForEach-Object { ($_ -split '\s+')[1] } | Where-Object { $_ } | Sort-Object -Unique)
Write-Host ">> installing $($archNames.Count) pinned MINGW64 packages from [natron-arch]"
Bash ('pacman -S --needed --noconfirm ' + ($archNames -join ' '))

# ---- 4b. legacy-DLL fixes (sonames MSYS2 has since dropped; see ENVIRONMENT.md fixes 5/7/8) ----
# libopenjph-0.31.dll  <- OIIO 3.1.15 (archived) imports it; current repo ships 0.32
# libbluray-3.dll      <- pinned ffmpeg 8.1.2 imports it; current repo ships soname 4
# libopencv_*-413.dll  <- oiiotool/av* tools of OIIO 3.1.15; current repo ships 5.0.0
# ggml.dll (stub)      <- avfilter-11 (ffmpeg 8.1.2) imports ggml_backend_load_all; real ggml
#                         now ships sonamed (ggml-0.dll) and its static init asserts if a
#                         second copy loads under a different name; old ggml.dll-era builds
#                         no longer load (emutls/openblas symbols removed). Stub = one no-op
#                         export; whisper/llama keep using the real ggml-0.dll family.
# libcrypto-3/libssl-3 <- archived 2026-10 packages (libsrt 1.5.7 etc.) were built against
#                         OpenSSL 3 while the current base host ships OpenSSL 4 (libcrypto-4).
#                         Keep the OpenSSL 3 DLLs alongside the OpenSSL 4 ones.
$LEGACY_PKGS = @(
  @{ pkg = 'mingw-w64-x86_64-openjph-0.31.0-1-any.pkg.tar.zst';  dlls = 'libopenjph*.dll';      check = 'libopenjph-0.31.dll' },
  @{ pkg = 'mingw-w64-x86_64-libbluray-1.4.1-1-any.pkg.tar.zst'; dlls = 'libbluray-3.dll';      check = 'libbluray-3.dll' },
  @{ pkg = 'mingw-w64-x86_64-opencv-4.13.0-3-any.pkg.tar.zst';   dlls = 'libopencv_*-413*.dll'; check = 'libopencv_videoio-413.dll' },
  @{ pkg = 'mingw-w64-x86_64-openssl-3.6.5-1-any.pkg.tar.zst';  dlls = 'libcrypto-3-x64.dll libssl-3-x64.dll'; check = 'libcrypto-3-x64.dll' }
)
foreach ($l in $LEGACY_PKGS) {
  if (Test-Path "$MSYS\mingw64\bin\$($l.check)") { continue }
  $dst = Join-Path $pkgDir $l.pkg
  if (-not (Test-Path $dst)) {
    Write-Host ">> downloading $($l.pkg)"
    Invoke-WebRequest -Uri "$ARCH_REPO_URL/$($l.pkg)" -OutFile $dst -UserAgent 'opencode'
  }
  Write-Host ">> staging legacy DLLs from $($l.pkg)"
  $pkgPosix = ToPosix $dst
  $dllSrc = @($l.dlls -split '\s+' | Where-Object { $_ } | ForEach-Object { "/c/msys64/var/tmp/dllfix/mingw64/bin/$_" }) -join ' '
  Bash "mkdir -p /c/msys64/var/tmp/dllfix && tar -xf $pkgPosix -C /c/msys64/var/tmp/dllfix && cp $dllSrc /c/msys64/mingw64/bin/"
}
if (-not (Probe 'grep -q ggml_backend_load_all /c/msys64/mingw64/bin/ggml.dll')) {
  Write-Host '>> building ggml.dll stub (avfilter-11 needs ggml_backend_load_all)'
  $stubC = "$MSYS\var\tmp\dllfix\ggml_stub.c"
  New-Item -ItemType Directory -Force -Path (Split-Path $stubC) | Out-Null
  [System.IO.File]::WriteAllText($stubC, "void ggml_backend_load_all(void) { }`n")
  Bash '/c/msys64/mingw64/bin/gcc.exe -shared -o /c/msys64/mingw64/bin/ggml.dll /c/msys64/var/tmp/dllfix/ggml_stub.c -O2 -s'
}

# ---- 5. full dependency set from the fork's phase 00 ----
# This script lives at <repo>/tools/win-build/ci/ in the Natron3D-dev repo.
# The CI checkout puts the repo at <workspace>/Natron (the layout
# tools/win-build expects); $root is the workspace holding Natron/ + siblings.
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$root = Split-Path $repoRoot -Parent
if (-not (Test-Path (Join-Path $root 'Natron\tools\win-build\00-deps.sh'))) {
  throw "expected the Natron checkout at $root\Natron (tools/win-build/00-deps.sh missing)"
}
$rootPosix = ToPosix $root
Write-Host '>> running Natron/tools/win-build/00-deps.sh'
Bash "cd $rootPosix && bash Natron/tools/win-build/00-deps.sh"

# ---- 6. verify ----
Write-Host '>> toolchain check'
Bash '/c/msys64/mingw64/bin/gcc --version | head -1; /c/msys64/mingw64/bin/cmake --version | head -1; /c/msys64/mingw64/bin/python --version; /c/msys64/mingw64/bin/oiiotool --version; /c/msys64/mingw64/bin/ffmpeg -version 2>/dev/null | head -1; ls /c/msys64/mingw64/bin/libOpenImageIO-3.1.dll /c/msys64/mingw64/bin/libOpenColorIO_2_5.dll /c/msys64/mingw64/bin/Qt6Core.dll /c/msys64/mingw64/bin/ggml.dll /c/msys64/mingw64/bin/libcrypto-3-x64.dll'

Write-Host ''
Write-Host 'MSYS2 toolchain ready. Next: build phases in the MINGW64 shell:'
Write-Host "  cd $rootPosix/Natron && bash tools/win-build/01-clone.sh && ... 05-plugins.sh, 06-install.sh, 07-verify.sh"
Write-Host "  (or ./tools/win-build/build-all.sh; phase 00 is a no-op after this script)"
