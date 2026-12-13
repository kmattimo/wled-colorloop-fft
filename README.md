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

### Colorloop Pulse / Colorloop Pulse W (v2)

Same idea, rebuilt for subtle, controllable results. Differences from v1:
- reacts to **beats** (a jump above the band's own ~1 s average), not to loudness, so a
  sustained bassline or a loud track doesn't hold the light down;
- you choose the **frequency band**;
- attack/release are real times, so they feel the same at any FPS;
- smooth floating-point envelope (no coarse 8-bit steps on slow fades);
- uses the segment's palette if one is selected, otherwise a rainbow.

| Control | Pulse | Pulse W |
| --- | --- | --- |
| Colour speed (sx) | colour-loop speed (same scale as v1) | same |
| Depth (ix) | how far the light dips (or flashes); low = subtle | same |
| Release (c1) | fade-back time, 30 ms - 3 s (160 ~ 0.5 s) | same |
| Custom 2 (c2) | **Attack**: 5 - 500 ms (40 ~ 10 ms) | **White mix**: adds W for softer, pastel colours |
| Band (c3) | frequency band, see below | same |
| Flash (o1) | brighten on beats instead of dipping | same |
| Wide band (o2) | use band - 1 .. band + 1 | same |
| Beats nudge colour (o3) | colour loop speeds up during hits | same |

The Band slider runs 0-31; every 2 steps is one of audioreactive's 16 bands (at its
default 22 kHz sampling): 0-1 = 43-86 Hz (sub-bass), 2-3 = 86-129, 4-5 = 129-216,
6-7 = 216-301, 8-9 = 301-430, 10-11 = 430-560, 12-13 = 560-818, 14-15 = 818-1120,
16-17 = 1.1-1.4 kHz, 18-19 = 1.4-1.9 kHz, 20-21 = 1.9-2.4 kHz, 22-23 = 2.4-3 kHz,
24-25 = 3-3.7 kHz, 26-27 = 3.7-4.5 kHz, 28-29 = 4.5-7.1 kHz, 30-31 = 7.1-9.3 kHz.

v1 note: since WLED 16, rainbow effects take their white channel from the segment's
primary colour. If v1 looks washed out on RGBW, set the primary colour's W to 0.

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

## Local builds (fast iteration)

```powershell
.\tools\build.ps1 -Flash      # build stock WLED + this usermod, OTA-flash wled.klfm.me
```

Keeps a WLED checkout at the release tag in `~\wled-build\wled` (outside this repo: the
usermod is linked as a whole folder, so a WLED tree inside it would be compiled twice).
Uncommitted edits to `colorloop_fft.cpp` are included. First build ~2 min, then ~25 s.
Needs PlatformIO (`~\.platformio`), git and Node.js.

The device must accept uploads from your computer: in WLED 16 untick
*Config > Security & Updates > Only allow update from same network/WiFi* if the computer
is on another subnet/VLAN.

## Upgrading WLED itself

Nothing to merge. If a WLED release changes the effect API, the daily build fails
(no release is published) and `colorloop_fft.cpp` needs a small update.
Things to watch: WLED 17 replaces the in-tree `audioreactive` with "Audioreactive V2";
the effect reads `um_data->u_data[2]` (FFT bins) and `USERMOD_ID_AUDIOREACTIVE`.
The workflow builds the latest *stable* release, so 17 only arrives once it ships.
