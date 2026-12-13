#include "wled.h"

/*
 * Colorloop (FFT)
 *
 * Cycles the whole segment through a rainbow (like "Colorloop") and reacts to
 * bass in a smooth way: bass hits dim/flash the light with a fast attack and an
 * adjustable release, and optionally speed up the colour cycle.
 * Made for non-addressable (analog/PWM) RGBW strips, where every LED shows one colour.
 *
 * Needs the audioreactive usermod for real input; without it WLED's sound
 * simulation is used.
 *
 * Sliders:
 *   Speed     (sx) base colour-cycle speed
 *   Intensity (ix) how deep the bass flashes go (higher = more flashing)
 *   Custom 1  (c1) release time: how slowly the light recovers after a hit
 *   Custom 2  (c2) how much bass speeds up the colour cycle
 *
 * Effect metadata format: https://kno.wled.ge/interfaces/json-api/#effect-metadata
 */

static um_data_t* getAudioDataOrSim() {
  um_data_t *um_data;
  if (!UsermodManager::getUMData(&um_data, USERMOD_ID_AUDIOREACTIVE)) {
    um_data = simulateSound(SEGMENT.soundSim);
  }
  return um_data;
}

static void mode_colorloop_fft(void) {
  // Per-segment state (was function-static in the fork, which shared it between segments)
  //   aux0: rainbow position (16-bit, upper byte is the colour wheel index)
  //   aux1: smoothed brightness pulse (0-255)
  if (SEGENV.call == 0) {
    SEGENV.aux0 = 0;
    SEGENV.aux1 = 0;
  }
  uint16_t rainbowOffset = SEGENV.aux0;
  uint8_t  smoothedPulse = SEGENV.aux1;

  um_data_t *um_data = getAudioDataOrSim();
  uint8_t *fftResult = (uint8_t*)um_data->u_data[2];
  uint8_t bassLevel = fftResult[0]; // lowest FFT band only

  // Intensity sets the minimum brightness; inverted so more intensity = more flashing
  uint8_t minBrightness = 255 - SEGMENT.intensity;

  // Loud bass -> darker; map the inverted level into [minBrightness, 255]
  uint8_t inverted = 255 - bassLevel;
  uint8_t targetPulse = minBrightness + scale8(inverted, 255 - minBrightness);

  uint8_t bassSpeedBoost = 0;
  if (targetPulse > smoothedPulse) {
    // Fast rise: halfway to target each frame
    smoothedPulse += (targetPulse - smoothedPulse) >> 1;
    // Speed boost on attack only
    bassSpeedBoost = scale8(bassLevel, SEGMENT.custom2);
  } else {
    // Slow fall: custom1 (0-255) becomes a 0-7 bit shift
    uint8_t releaseShift = SEGMENT.custom1 >> 5;
    smoothedPulse += (targetPulse - smoothedPulse) >> releaseShift;
  }

  rainbowOffset += ((SEGMENT.speed >> 2) + 2) + bassSpeedBoost;

  uint32_t color = SEGMENT.color_wheel(rainbowOffset >> 8);
  color = color_blend(BLACK, color, smoothedPulse);
  SEGMENT.fill(color);

  SEGENV.aux0 = rainbowOffset;
  SEGENV.aux1 = smoothedPulse;
}
// 01 = works on single LED / 1D; f = uses FFT data
static const char _data_FX_MODE_COLORLOOP_FFT[] PROGMEM =
  "Colorloop (FFT)@Base Speed,Intensity,Release Time,React Speed;;!;01f;sx=20,ix=180,c1=160,c2=64";


class ColorloopFftUsermod : public Usermod {
 public:
  void setup() override {
    // 255 = let WLED pick a free effect ID. The ID can change between WLED
    // versions; tools/flash.ps1 re-points presets that used the old one.
    strip.addEffect(255, &mode_colorloop_fft, _data_FX_MODE_COLORLOOP_FFT);
  }
  void loop() override {}
};

static ColorloopFftUsermod colorloop_fft;
REGISTER_USERMOD(colorloop_fft);
