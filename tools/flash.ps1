<#
.SYNOPSIS
  OTA-flash a WLED controller with the latest firmware from this repo's GitHub releases
  (stock WLED + Colorloop (FFT)), and keep presets pointing at the effect.

.DESCRIPTION
  1. Backs up cfg.json and presets.json from the device.
  2. Skips if the device already runs the newest release (unless -Force).
  3. Downloads the release .bin (or uses -Bin) and checks its sha256.
  4. Uploads it to /update and waits for the device to come back.
  5. The effect's ID is assigned at boot and can change between WLED versions. If it
     changed, presets that used the old ID are rewritten to the new one and re-uploaded.

  Works in Windows PowerShell 5.1 and PowerShell 7. Uses curl.exe for uploads.

.EXAMPLE
  .\flash.ps1 -WhatIf
  .\flash.ps1
  .\flash.ps1 -Bin C:\path\firmware.bin -SkipValidation   # local build; skip WLED's release-name check
#>
[CmdletBinding(SupportsShouldProcess)]
param(
  [string]$Device = 'wled.klfm.me',
  [string]$Repo = 'kmattimo/wled-colorloop-fft',
  [string]$Bin,                     # flash this local file instead of the latest release
  [string]$EffectName = 'Colorloop (FFT)',
  [string]$BackupDir = (Join-Path $HOME 'wled-backups'),
  [switch]$SkipValidation,          # tick WLED's "Ignore firmware validation" (release-name check)
  [switch]$Force,
  # WLED settings PIN (Config > Security & Updates), 4 digits, alone in this file. If the file
  # is missing, no PIN is sent (fine while the device has no PIN). Never printed.
  [string]$PinFile = (Join-Path $HOME '.wled\pin')
)
$ErrorActionPreference = 'Stop'
$base = "http://$Device"

function Get-Json($path) { Invoke-RestMethod -Uri "$base$path" -TimeoutSec 15 }

# Unlock the settings PIN for 15 minutes (WLED locks it again on reboot).
$pin = if (Test-Path $PinFile) { (Get-Content $PinFile -Raw).Trim() } else { '' }
if ($pin -and $pin -notmatch '^\d{4}$') { throw "$PinFile must contain just the 4-digit PIN" }
function Unlock-Pin {
  if (-not $pin) { return }
  $body = @{ pin = $pin } | ConvertTo-Json -Compress
  Invoke-RestMethod -Uri "$base/json/state" -Method Post -ContentType 'application/json' -Body $body -WhatIf:$false | Out-Null
}
function Assert-Unlocked([string]$text) {
  if ($text -match 'unlock settings using PIN') {
    throw "Device is PIN-locked: $(if ($pin) { "the PIN in $PinFile was rejected" } else { "put the PIN in $PinFile" }). (After a wrong PIN WLED ignores attempts for 3 s.)"
  }
}
function Get-EffectId($name) {
  # PS 5.1 returns a JSON array as one object; ForEach-Object unrolls it
  $eff = @(Get-Json '/json/eff' | ForEach-Object { $_ })
  for ($i = 0; $i -lt $eff.Count; $i++) { if ($eff[$i] -eq $name) { return $i } }
  return $null
}

# --- current state -------------------------------------------------------------------------
$info = Get-Json '/json/info'
Write-Host "Device $Device runs WLED $($info.ver) (build $($info.vid), release '$($info.release)')"
$oldId = Get-EffectId $EffectName
Write-Host "'$EffectName' is effect $(if ($null -ne $oldId) { $oldId } else { '(not present)' })"

# --- backup --------------------------------------------------------------------------------
Unlock-Pin
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$bdir = Join-Path $BackupDir "$Device-$stamp"
New-Item -ItemType Directory -Force $bdir -WhatIf:$false | Out-Null
foreach ($f in 'cfg.json', 'presets.json') {
  Invoke-WebRequest -Uri "$base/$f" -OutFile (Join-Path $bdir $f) -UseBasicParsing -TimeoutSec 15
}
Write-Host "Backed up cfg.json and presets.json to $bdir"

# --- pick firmware -------------------------------------------------------------------------
$tmp = Join-Path ([IO.Path]::GetTempPath()) "wled-flash-$stamp"
New-Item -ItemType Directory -Force $tmp -WhatIf:$false | Out-Null
if ($Bin) {
  $fw = (Resolve-Path $Bin).Path
  Write-Host "Using local firmware $fw"
} else {
  $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers @{ 'User-Agent' = 'wled-flash' }
  $asset = $rel.assets | Where-Object { $_.name -like '*.bin' } | Select-Object -First 1
  $sum = $rel.assets | Where-Object { $_.name -like '*.bin.sha256' } | Select-Object -First 1
  if (-not $asset) { throw "Release $($rel.tag_name) has no .bin asset" }
  Write-Host "Latest release: $($rel.tag_name) ($($asset.name))"
  # Tag looks like v16.0.1-fx.abc1234; the device reports 16.0.1. Same WLED + same usermod build => skip.
  $marker = Join-Path $BackupDir "$Device.last-flashed.txt"
  $last = if (Test-Path $marker) { (Get-Content $marker -Raw).Trim() } else { '' }
  if (-not $Force -and $last -eq $rel.tag_name -and $info.release -eq 'ESP32_klfm') {
    Write-Host "Already on $($rel.tag_name). Nothing to do (use -Force to reflash)."
    return
  }
  $fw = Join-Path $tmp $asset.name
  Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $fw -UseBasicParsing
  if ($sum) {
    $sf = Join-Path $tmp $sum.name
    Invoke-WebRequest -Uri $sum.browser_download_url -OutFile $sf -UseBasicParsing
    $want = ((Get-Content $sf -Raw).Trim() -split '\s+')[0].ToLower()
    $have = (Get-FileHash $fw -Algorithm SHA256).Hash.ToLower()
    if ($want -ne $have) { throw "sha256 mismatch for $($asset.name)" }
    Write-Host "sha256 OK"
  }
}
$size = (Get-Item $fw).Length
if ($size -gt 0x180000) { throw "Firmware is $size bytes, larger than the 1.5 MB OTA slot" }

if (-not $PSCmdlet.ShouldProcess($Device, "OTA flash $(Split-Path $fw -Leaf) ($size bytes)")) { return }

# --- flash ---------------------------------------------------------------------------------
# skipValidation must come before the file, as in WLED's own form
$curlArgs = @('-sS', '--max-time', '300')
if ($SkipValidation) { $curlArgs += @('-F', 'skipValidation=1') }
$curlArgs += @('-F', "update=@$fw")
$resp = & curl.exe @curlArgs "$base/update"
if ($LASTEXITCODE -ne 0) { throw "Upload failed (curl exit $LASTEXITCODE)" }
$plain = ($resp -replace '<[^>]+>', ' ' -replace '\s+', ' ').Trim()
Assert-Unlocked $plain
Write-Host "Device says: $(if ($plain -match '(?i)Update successful') { 'Update successful' } else { $plain })"
if ($plain -notmatch '(?i)Update successful') {
  if ($plain -match '(?i)not on local subnet') {
    throw "Device refused: this computer isn't on its subnet. In WLED: Config > Security & Updates, untick 'Only allow update from same network/WiFi' (allows any private-network address), then retry."
  }
  throw "Device did not accept the update"
}

Write-Host 'Waiting for reboot...'
Start-Sleep -Seconds 10
$new = $null
for ($i = 0; $i -lt 30 -and -not $new; $i++) {
  try { $new = Get-Json '/json/info' } catch { Start-Sleep -Seconds 3 }
}
if (-not $new) { throw "Device did not come back within ~2 minutes. Backups are in $bdir" }
Write-Host "Now running WLED $($new.ver) (build $($new.vid), release '$($new.release)')"
if (-not $Bin) { Set-Content -Path (Join-Path $BackupDir "$Device.last-flashed.txt") -Value $rel.tag_name }

# --- keep presets on the effect -------------------------------------------------------------
$newId = Get-EffectId $EffectName
if ($null -eq $newId) { Write-Warning "'$EffectName' is missing from the new firmware!"; return }
Write-Host "'$EffectName' is now effect $newId"
if ($null -ne $oldId -and $oldId -ne $newId) {
  $presetsPath = Join-Path $bdir 'presets.json'
  $text = [IO.File]::ReadAllText($presetsPath)
  $pattern = '"fx"\s*:\s*' + $oldId + '(?=\s*[,}])'
  $count = ([regex]::Matches($text, $pattern)).Count
  if ($count -gt 0) {
    $fixed = [regex]::Replace($text, $pattern, '"fx":' + $newId)
    $out = Join-Path $tmp 'presets.json'
    [IO.File]::WriteAllText($out, $fixed, (New-Object Text.UTF8Encoding $false))
    Unlock-Pin   # the reboot locked it again
    $r = & curl.exe -sS --max-time 30 -F "file=@$out;filename=/presets.json" "$base/upload"
    Assert-Unlocked "$r"
    Write-Host "Re-pointed $count preset segment(s) from effect $oldId to ${newId}: $r"
  }
  # The boot preset was applied before the rewrite, and WLED won't re-apply the active
  # preset, so move any segment still showing the old ID over directly.
  $state = Get-Json '/json/state'
  $segs = @($state.seg | ForEach-Object { $_ } | Where-Object { $_.fx -eq $oldId } | ForEach-Object { @{ id = $_.id; fx = $newId } })
  if ($segs.Count -gt 0) {
    $body = @{ seg = $segs } | ConvertTo-Json -Depth 4 -Compress
    Invoke-RestMethod -Uri "$base/json/state" -Method Post -ContentType 'application/json' -Body $body | Out-Null
    Write-Host "Switched $($segs.Count) running segment(s) to effect $newId"
  }
}
Write-Host 'Done.'
