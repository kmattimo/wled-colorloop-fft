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


/*
 * Colorloop Pulse (v2): two variants sharing one engine.
 *
 *   1. Pick a frequency band (Custom 3 = band 0-15, Wide = band +/- 1).
 *   2. Beat detection: compare the band's level to its own slow average (~1 s), so the
 *      light reacts to kicks and onsets, not to how loud the track is. A sustained
 *      bassline or a loud passage doesn't hold the light down.
 *   3. Envelope: rises with the attack time, falls with the release time. Times are in
 *      real milliseconds, so they feel the same at any FPS setting.
 *   4. Brightness = 1 - depth * envelope (dip), or brightens instead with "Flash".
 *   5. Colour: rainbow loop (or the segment's palette, if one is selected), at a speed
 *      that is also time-based. "Beats nudge colour" speeds the loop up during hits.
 *
 * "Attack" variant: Custom 2 = attack time, pure colours (white channel off).
 * "White" variant:  Custom 2 = white mix (RGBW: adds the W channel for softer, pastel
 *                   colours), attack fixed at ~15 ms.
 */
struct PulseState {
  uint32_t lastMs;
  float hue;    // 0..256 position on the colour wheel
  float env;    // 0..1 envelope
  float avg;    // 0..1 slow average of the band level (beat baseline)
};

// Map a 0-255 slider to a time constant between lo and hi ms, exponentially,
// so small values give fine control over short times.
static float sliderToMs(uint8_t v, float lo, float hi) {
  return lo * powf(hi / lo, v / 255.0f);
}

static void colorloopPulse(bool whiteVariant) {
  if (!SEGENV.allocateData(sizeof(PulseState))) { SEGMENT.fill(SEGCOLOR(0)); return; }
  PulseState *st = reinterpret_cast<PulseState*>(SEGENV.data);
  const uint32_t now = strip.now;
  if (SEGENV.call == 0) {
    st->lastMs = now; st->hue = 0.0f; st->env = 0.0f; st->avg = 0.0f;
  }
  float dt = float(now - st->lastMs);
  if (dt > 100.0f) dt = 100.0f;   // after a pause/stall, don't jump
  if (dt < 0.0f)   dt = 0.0f;     // timebase changes can move strip.now backwards
  st->lastMs = now;

  // --- 1. band level, 0..1 ---
  um_data_t *um_data = getAudioDataOrSim();
  const uint8_t *fft = (const uint8_t*)um_data->u_data[2];
  const int band = SEGMENT.custom3 >> 1;          // 0-31 slider -> 16 bands
  float level;
  if (SEGMENT.check2) {                           // Wide: average band-1..band+1
    const int lo = band > 0 ? band - 1 : 0;
    const int hi = band < 15 ? band + 1 : 15;
    unsigned sum = 0;
    for (int b = lo; b <= hi; b++) sum += fft[b];
    level = sum / (255.0f * (hi - lo + 1));
  } else {
    level = fft[band] / 255.0f;
  }

  // --- 2. beat detection against a ~1 s average ---
  st->avg += (level - st->avg) * (1.0f - expf(-dt / 1000.0f));
  float drive = (level - st->avg) / 0.35f;        // a jump of ~35% of full scale = full hit
  if (drive < 0.0f) drive = 0.0f;
  if (drive > 1.0f) drive = 1.0f;

  // --- 3. envelope with real-time attack/release ---
  const float attackMs  = whiteVariant ? 15.0f : sliderToMs(SEGMENT.custom2, 5.0f, 500.0f);
  const float releaseMs = sliderToMs(SEGMENT.custom1, 30.0f, 3000.0f);
  const float tau = (drive > st->env) ? attackMs : releaseMs;
  st->env += (drive - st->env) * (1.0f - expf(-dt / tau));

  // --- 4. brightness ---
  const float depth = SEGMENT.intensity / 255.0f;
  float bri = SEGMENT.check1 ? (1.0f - depth) + depth * st->env   // Flash
                             : 1.0f - depth * st->env;            // Dip
  if (bri < 0.0f) bri = 0.0f;
  if (bri > 1.0f) bri = 1.0f;

  // --- 5. colour ---
  // Base rate matches the original effect at 42 FPS: ((speed/4)+2)/256 wheel steps per frame.
  float rate = (((SEGMENT.speed >> 2) + 2) / 256.0f) / 24.0f;     // wheel steps per ms
  if (SEGMENT.check3) rate *= 1.0f + 4.0f * st->env;              // beats nudge colour
  st->hue += rate * dt;
  while (st->hue >= 256.0f) st->hue -= 256.0f;
  const uint8_t pos = uint8_t(st->hue);

  uint32_t c;
  if (SEGMENT.palette) {
    c = SEGMENT.color_from_palette(pos, false, true, 0);
  } else {
    CRGBW rgb = CHSV32(uint16_t(st->hue * 256.0f), 255, 255);     // 16-bit hue: smooth slow loops
    c = rgb.color32;
  }
  uint8_t r = R(c), g = G(c), b = B(c), w = 0;
  if (whiteVariant) {
    // Mix in the white channel; pull RGB down a little so total light stays similar.
    const uint8_t mix = SEGMENT.custom2;
    w = mix;
    const uint8_t keep = 255 - (mix >> 1);
    r = scale8(r, keep); g = scale8(g, keep); b = scale8(b, keep);
  }
  const uint16_t k = uint16_t(bri * 256.0f);                      // 0..256
  r = (r * k) >> 8; g = (g * k) >> 8; b = (b * k) >> 8; w = (w * k) >> 8;
  SEGMENT.fill(RGBW32(r, g, b, w));
}

static void mode_colorloop_pulse(void)       { colorloopPulse(false); }
static void mode_colorloop_pulse_white(void) { colorloopPulse(true); }

// Sliders: sx, ix, c1, c2, c3; checkboxes o1, o2, o3. 01 = single LED / 1D, f = FFT.
static const char _data_FX_MODE_COLORLOOP_PULSE[] PROGMEM =
  "Colorloop Pulse@Colour speed,Depth,Release,Attack,Band,Flash,Wide band,Beats nudge colour;;!;01f;"
  "sx=20,ix=120,c1=160,c2=40,c3=0,o1=0,o2=1,o3=0";
static const char _data_FX_MODE_COLORLOOP_PULSE_WHITE[] PROGMEM =
  "Colorloop Pulse W@Colour speed,Depth,Release,White mix,Band,Flash,Wide band,Beats nudge colour;;!;01f;"
  "sx=20,ix=120,c1=160,c2=96,c3=0,o1=0,o2=1,o3=0";


class ColorloopFftUsermod : public Usermod {
 public:
  void setup() override {
    // 255 = let WLED pick a free effect ID. The ID can change between WLED
    // versions; tools/flash.ps1 re-points presets that used the old one.
    strip.addEffect(255, &mode_colorloop_fft, _data_FX_MODE_COLORLOOP_FFT);
    strip.addEffect(255, &mode_colorloop_pulse, _data_FX_MODE_COLORLOOP_PULSE);
    strip.addEffect(255, &mode_colorloop_pulse_white, _data_FX_MODE_COLORLOOP_PULSE_WHITE);
  }
  void loop() override {}
};

static ColorloopFftUsermod colorloop_fft;
REGISTER_USERMOD(colorloop_fft);
