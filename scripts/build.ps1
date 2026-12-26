<#
.SYNOPSIS
  Builds ProsperoTorrent on Windows 11 through WSL2 (default) or Docker Desktop.
.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\build.ps1            # WSL2, distribution "Ubuntu-24.04"
  powershell -ExecutionPolicy Bypass -File scripts\build.ps1 -Setup     # the same, installs Ubuntu packages first (sudo)
  powershell -ExecutionPolicy Bypass -File scripts\build.ps1 -Docker    # Docker Desktop instead of a WSL distribution
#>
param([string]$Distro = "Ubuntu-24.04", [switch]$Setup, [switch]$Docker, [switch]$Test, [int]$Jobs = 0)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if ($Jobs -le 0) { $Jobs = [Math]::Max(1, [Environment]::ProcessorCount - 2) }
$flags = @()
if ($Test) { $flags += "--test" }

if ($Docker) {
  docker build -t prosperotorrent-build:1 -f "$root\scripts\Dockerfile" "$root"
  if ($LASTEXITCODE -ne 0) { throw "docker build failed. Is Docker Desktop running?" }
  docker run --rm -v "${root}:/src" -v prosperotorrent-work:/work -e PT_WORK=/work -e PT_JOBS=$Jobs prosperotorrent-build:1 bash /src/scripts/build.sh @flags
  if ($LASTEXITCODE -ne 0) { throw "build failed" }
} else {
  # wsl.exe prints UTF-16; strip the NUL characters before comparing names
  $list = @(wsl.exe --list --quiet) | ForEach-Object { ($_ -replace "`0", "").Trim() } | Where-Object { $_ }
  if ($list -notcontains $Distro) {
    throw "WSL distribution '$Distro' was not found. Install it with: wsl --install -d $Distro   (or use -Docker, or -Distro <name>)"
  }
  # --exec: no shell in between, so paths and arguments arrive unchanged
  $src = (wsl.exe -d $Distro --exec wslpath -a ($root -replace "\\", "/")).Trim()
  if ($Setup) { $flags = @("--apt") + $flags }
  wsl.exe -d $Distro --exec bash "$src/scripts/build.sh" --jobs $Jobs @flags
  if ($LASTEXITCODE -ne 0) { throw "build failed" }
}
Get-Content (Join-Path $root "dist\SHA256SUMS")
