<#
.SYNOPSIS
  Build stock WLED + audioreactive + this usermod locally, optionally OTA-flash it.

.DESCRIPTION
  Keeps a WLED checkout in ~\wled-build\wled (outside this repo: the usermod is linked
  as a whole folder, so a WLED tree inside it would be compiled twice) at a release tag, writes its
  platformio_override.ini (same settings as the GitHub workflow), builds with
  PlatformIO and copies the firmware to ~\wled-build\. The usermod is linked from this repo,
  so edits to colorloop_fft.cpp are picked up without committing.
  Incremental builds take well under a minute after the first one.

.EXAMPLE
  .\tools\build.ps1              # build only
  .\tools\build.ps1 -Flash       # build, then OTA-flash wled.klfm.me
  .\tools\build.ps1 -WledTag v16.0.2 -Flash
#>
param(
  [string]$WledTag = 'v16.0.1',
  [switch]$Flash,
  [string]$Device = 'wled.klfm.me'
)
$ErrorActionPreference = 'Stop'
$repo  = Split-Path $PSScriptRoot -Parent
$build = Join-Path $HOME 'wled-build'
$wled  = Join-Path $build 'wled'
$pio   = Join-Path $HOME '.platformio\penv\Scripts\pio.exe'
$envName = 'esp32dev_klfm'
if (-not (Test-Path $pio)) { throw "PlatformIO not found at $pio" }

# git writes progress to stderr; don't let PS 5.1 treat that as an error
function Invoke-Git { $ErrorActionPreference = 'Continue'; & git @args 2>&1 | Write-Host; if ($LASTEXITCODE) { throw "git $args failed" } }

New-Item -ItemType Directory -Force $build | Out-Null
if (-not (Test-Path (Join-Path $wled '.git'))) {
  Invoke-Git clone --depth 1 --branch $WledTag https://github.com/wled/WLED.git $wled
  $fresh = $true
} else {
  $have = (& git -C $wled describe --tags --exact-match 2>$null)
  if ($have -ne $WledTag) {
    Write-Host "Switching WLED checkout from '$have' to $WledTag"
    Invoke-Git -C $wled fetch --depth 1 origin "refs/tags/${WledTag}:refs/tags/$WledTag"
    Invoke-Git -C $wled checkout -q $WledTag
    $fresh = $true
  }
}
if ($fresh -or -not (Test-Path (Join-Path $wled 'node_modules'))) {
  Push-Location $wled; try { & npm ci --no-audit --no-fund; if ($LASTEXITCODE) { throw 'npm ci failed' } } finally { Pop-Location }
}

$repoFwd = $repo -replace '\\', '/'
@"
[platformio]
default_envs = $envName

[env:$envName]
extends = env:esp32dev
custom_usermods =
  audioreactive
  wled-colorloop-fft = symlink://$repoFwd
build_flags = `${env:esp32dev.build_flags}
  -D WLED_RELEASE_NAME=\"ESP32_klfm\"
  -D WLED_REPO=\"kmattimo/wled-colorloop-fft\"
  -D SERVERNAME="\"WLED_KLFM\""
"@ | Set-Content -Path (Join-Path $wled 'platformio_override.ini') -Encoding ASCII

Push-Location $wled
try { & $pio run -e $envName; if ($LASTEXITCODE) { throw 'Build failed' } } finally { Pop-Location }

$bin = Join-Path $wled ".pio\build\$envName\firmware.bin"
$sha = (& git -C $repo rev-parse --short HEAD)
$dirty = if (& git -C $repo status --porcelain) { '-dirty' } else { '' }
$out = Join-Path $build ("WLED_{0}-local.{1}{2}_ESP32_klfm.bin" -f $WledTag.TrimStart('v'), $sha, $dirty)
Copy-Item $bin $out -Force
Write-Host "Firmware: $out ($((Get-Item $out).Length) bytes)"

if ($Flash) { & (Join-Path $PSScriptRoot 'flash.ps1') -Device $Device -Bin $out }
