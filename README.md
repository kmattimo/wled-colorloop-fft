# wled-colorloop-fft

A WLED usermod that adds one effect, **Colorloop (FFT)**, to otherwise stock WLED.

It cycles the whole segment through a rainbow (like *Colorloop*) and reacts to bass:
bass hits dim the light with a fast attack and an adjustable release, and can speed
up the colour cycle. It is made for non-addressable (analog/PWM) RGBW strips, where
the whole strip is one colour. It needs the `audioreactive` usermod for real input.

| Slider | Meaning | Default |
| --- | --- | --- |
| Base Speed (sx) | colour-cycle speed | 20 |
| Intensity (ix) | depth of the bass flashes (higher = more flashing) | 180 |
| Release Time (c1) | how slowly the light recovers after a hit | 160 |
| React Speed (c2) | how much bass speeds up the colour cycle | 64 |

## How it stays "stock"

WLED's source is never modified. WLED 16+ can load a usermod from a git URL, so a
build is just the official release tag plus this repo:

```ini
# platformio_override.ini in a checkout of wled/WLED at a release tag
[env:esp32dev_klfm]
extends = env:esp32dev
custom_usermods =
  audioreactive
  https://github.com/kmattimo/wled-colorloop-fft.git
build_flags = ${env:esp32dev.build_flags}
  -D WLED_RELEASE_NAME=\"ESP32_klfm\"
  -D WLED_REPO=\"kmattimo/wled-colorloop-fft\"
```

`WLED_RELEASE_NAME=ESP32_klfm` matters: WLED 16 refuses an OTA image whose release
name differs from the running one, so stock `ESP32` images are refused (protecting the
effect) and these builds are accepted. `WLED_REPO` makes the device's update page
point at this repo's releases.

## Automatic builds

`.github/workflows/build.yml` runs daily. When WLED publishes a new stable release
(or this repo changes) it builds stock WLED + audioreactive + this usermod for
`esp32dev` and publishes `WLED_<version>_ESP32_klfm.bin` as a release here.

GitHub pauses scheduled workflows in repos with no activity for 60 days; re-enable it
under Actions if that happens (or run it by hand with *Run workflow*).

## Flashing

`tools/flash.ps1` (Windows PowerShell 5.1 or 7) OTA-flashes the latest release:

```powershell
.\tools\flash.ps1 -WhatIf     # back up config/presets, show what would be flashed
.\tools\flash.ps1             # flash
.\tools\flash.ps1 -Bin .\firmware.bin -SkipValidation   # a local build
```

It backs up `cfg.json` and `presets.json` to `~\wled-backups` first. The effect's ID is
assigned at boot (WLED gives usermod effects the next free slot), so it can change when
WLED adds effects; the script re-points presets that used the old ID.

## Upgrading WLED itself

Nothing to merge. If a WLED release changes the effect API, the daily build fails
(no release is published) and `colorloop_fft.cpp` needs a small update.
Things to watch: WLED 17 replaces the in-tree `audioreactive` with "Audioreactive V2";
the effect reads `um_data->u_data[2]` (FFT bins) and `USERMOD_ID_AUDIOREACTIVE`.
The workflow builds the latest *stable* release, so 17 only arrives once it ships.
