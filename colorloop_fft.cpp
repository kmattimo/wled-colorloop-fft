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
 * Colorloop Pulse and Colorloop Bass (v2), one engine:
 *
 *   1. Pick a frequency band (Custom 3 = band 0-15, Wide = band +/- 1).
 *   2. Drive (0..1):
 *      Pulse: reacts to hits. Tracks the band's recent floor (follows dips down fast,
 *             creeps up slowly) and recent peak (jumps up fast, decays slowly), and uses
 *             where the level sits between them. Dense tracks keep working because the
 *             floor sits in the small dips between kicks. Usermod setting "Beat threshold"
 *             (% of the floor-to-peak range) ignores small bumps.
 *      Bass:  follows the band level directly, like the original Colorloop (FFT).
 *   3. Envelope: rises with the attack time, falls with the release time, in real
 *      milliseconds (same feel at any FPS).
 *   4. Brightness = 1 - depth * envelope.
 *   5. Colour: rainbow loop (or the segment's palette), time-based speed; "Beats nudge
 *      colour" speeds it up with the envelope. White mix = W of the primary colour;
 *      "Hold white" keeps W at full while the colour dips.
 */
struct PulseState {
  uint32_t lastMs;
  float hue;    // 0..256 position on the colour wheel
  float env;    // 0..1 envelope
  float floor;  // 0..1 recent floor of the band level (Pulse)
  float peak;   // 0..1 recent peak of the band level (Pulse)
};

// Usermod setting, 0-100: % of the floor-to-peak range a hit must exceed (Pulse only).
static uint8_t pulseBeatThreshold = 10;

// Last values seen by the effect on the main segment, published in /json/info for tuning.
static float dbgLevel = 0.0f, dbgFloor = 0.0f, dbgPeak = 0.0f, dbgDrive = 0.0f, dbgEnv = 0.0f;

// Map a 0-255 slider to a time constant between lo and hi ms, exponentially,
// so small values give fine control over short times.
static float sliderToMs(uint8_t v, float lo, float hi) {
  return lo * powf(hi / lo, v / 255.0f);
}

// Exponential approach factor for a time constant
static inline float approach(float dt, float tauMs) { return 1.0f - expf(-dt / tauMs); }

static void colorloopEngine(bool bassMode) {
  if (!SEGENV.allocateData(sizeof(PulseState))) { SEGMENT.fill(SEGCOLOR(0)); return; }
  PulseState *st = reinterpret_cast<PulseState*>(SEGENV.data);
  const uint32_t now = strip.now;
  if (SEGENV.call == 0) {
    st->lastMs = now; st->hue = 0.0f; st->env = 0.0f; st->floor = 0.0f; st->peak = 0.0f;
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

  // --- 2. drive ---
  float drive;
  if (bassMode) {
    drive = level;
  } else {
    // floor: down fast (30 ms), up slow (1.5 s); peak: up fast (30 ms), down slow (2 s)
    st->floor += (level - st->floor) * approach(dt, level < st->floor ? 30.0f : 1500.0f);
    st->peak  += (level - st->peak)  * approach(dt, level > st->peak  ? 30.0f : 2000.0f);
    float range = st->peak - st->floor;
    if (range < 0.10f) range = 0.10f;             // quiet passages: don't amplify noise
    const float threshold = pulseBeatThreshold / 100.0f;
    drive = ((level - st->floor) / range - threshold) / (1.0f - threshold + 0.001f);
  }
  if (drive < 0.0f) drive = 0.0f;
  if (drive > 1.0f) drive = 1.0f;

  // --- 3. envelope with real-time attack/release ---
  const float attackMs  = sliderToMs(SEGMENT.custom2, 5.0f, 500.0f);
  const float releaseMs = sliderToMs(SEGMENT.custom1, 30.0f, 3000.0f);
  st->env += (drive - st->env) * approach(dt, drive > st->env ? attackMs : releaseMs);

  if (strip.getCurrSegmentId() == strip.getMainSegmentId()) {
    dbgLevel = level; dbgFloor = st->floor; dbgPeak = st->peak; dbgDrive = drive; dbgEnv = st->env;
  }

  // --- 4. brightness ---
  float bri = 1.0f - (SEGMENT.intensity / 255.0f) * st->env;
  if (bri < 0.0f) bri = 0.0f;

  // --- 5. colour ---
  // Base rate matches the original effect at 42 FPS: ((speed/4)+2)/256 wheel steps per frame.
  float rate = (((SEGMENT.speed >> 2) + 2) / 256.0f) / 24.0f;     // wheel steps per ms
  if (SEGMENT.check3) rate *= 1.0f + 4.0f * st->env;              // beats nudge colour
  st->hue += rate * dt;
  while (st->hue >= 256.0f) st->hue -= 256.0f;

  uint32_t c;
  if (SEGMENT.palette) {
    c = SEGMENT.color_from_palette(uint8_t(st->hue), false, true, 0);
  } else {
    CRGBW rgb = CHSV32(uint16_t(st->hue * 256.0f), 255, 255);     // 16-bit hue: smooth slow loops
    c = rgb.color32;
  }
  // White mix from the primary colour's W; pull RGB down a little so total light stays similar.
  const uint8_t mix = W(SEGCOLOR(0));
  const uint8_t keep = 255 - (mix >> 1);
  const uint16_t k = uint16_t(bri * 256.0f);                      // 0..256
  uint8_t r = (scale8(R(c), keep) * k) >> 8;
  uint8_t g = (scale8(G(c), keep) * k) >> 8;
  uint8_t b = (scale8(B(c), keep) * k) >> 8;
  uint8_t w = SEGMENT.check1 ? mix : uint8_t((mix * k) >> 8);    // Hold white
  SEGMENT.fill(RGBW32(r, g, b, w));
}

static void mode_colorloop_pulse(void) { colorloopEngine(false); }
static void mode_colorloop_bass(void)  { colorloopEngine(true); }

// Sliders: sx, ix, c1, c2, c3; checkboxes o1, o2, o3. Colours: primary (its W = white mix).
// 01 = single LED / 1D, f = FFT.
static const char _data_FX_MODE_COLORLOOP_PULSE[] PROGMEM =
  "Colorloop Pulse@Colour speed,Depth,Release,Attack,Band,Hold white,Wide band,Beats nudge colour;!;!;01f;"
  "sx=64,ix=210,c1=130,c2=190,c3=0,o1=0,o2=0,o3=1";
// Bass defaults mimic the original: eases into the bass (~0.3 s), snaps back (~45 ms).
static const char _data_FX_MODE_COLORLOOP_BASS[] PROGMEM =
  "Colorloop Bass@Colour speed,Depth,Release,Attack,Band,Hold white,Wide band,Bass nudges colour;!;!;01f;"
  "sx=64,ix=180,c1=20,c2=230,c3=0,o1=0,o2=0,o3=1";


class ColorloopFftUsermod : public Usermod {
 public:
  void setup() override {
    // 255 = let WLED pick a free effect ID. The ID can change between WLED
    // versions; tools/flash.ps1 re-points presets that used the old one.
    strip.addEffect(255, &mode_colorloop_fft, _data_FX_MODE_COLORLOOP_FFT);
    strip.addEffect(255, &mode_colorloop_pulse, _data_FX_MODE_COLORLOOP_PULSE);
    strip.addEffect(255, &mode_colorloop_bass, _data_FX_MODE_COLORLOOP_BASS);
  }
  void loop() override {}

  // Config > Usermods: beat threshold (0-100 % of full scale)
  void addToConfig(JsonObject& root) override {
    JsonObject top = root.createNestedObject(F("Colorloop Pulse"));
    top[F("beat-threshold")] = pulseBeatThreshold;
  }
  bool readFromConfig(JsonObject& root) override {
    JsonObject top = root[F("Colorloop Pulse")];
    bool complete = !top.isNull();
    complete &= getJsonValue(top[F("beat-threshold")], pulseBeatThreshold, (uint8_t)10);
    if (pulseBeatThreshold > 100) pulseBeatThreshold = 100;
    return complete;
  }

  // /json/info: live values from the main segment (0-100 %), for tuning.
  void addToJsonInfo(JsonObject& root) override {
    JsonObject user = root[F("u")];
    if (user.isNull()) user = root.createNestedObject(F("u"));
    JsonArray arr = user.createNestedArray(F("Colorloop lvl/floor/peak/drive/env %"));
    arr.add(int(dbgLevel * 100)); arr.add(int(dbgFloor * 100)); arr.add(int(dbgPeak * 100));
    arr.add(int(dbgDrive * 100)); arr.add(int(dbgEnv * 100));
  }
};

static ColorloopFftUsermod colorloop_fft;
REGISTER_USERMOD(colorloop_fft);
