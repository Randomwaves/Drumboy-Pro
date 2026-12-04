#include "SynthGraph.h"

#include <stdio.h>

// Graph: DRUM = the whole hit (windowMs), MELODIC = the first 8 periods of the note; y +-100 %.
// Wave WHITE with CYAN_DARK between it and 0, AD envelope MAGENTA, 9x9 MAGENTA node on its peak.
// Noise is a hash of the column, so the same view always gives the same pixels (diff redraw).
// Composer scratch: f 0 window ms, 1 amp px.

namespace panel {

const SynthGraph synthGraph;

namespace {

float hashNoise(int32_t n) {
    uint32_t x = (uint32_t)n * 747796405u + 2891336453u;
    x = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
    x = (x >> 22u) ^ x;
    return (float)(x & 0xFFFF) / 32767.5f - 1.0f;
}

float smoothNoise(float pos) {
    // value noise: linear interpolation between hashed points (pos in points)
    int32_t k = (int32_t)floorf(pos);
    float u = pos - (float)k;
    return hashNoise(k) * (1.0f - u) + hashNoise(k + 1) * u;
}

float foldUnit(float x) {
    // triangle fold into -1..1
    float y = fmodf(x + 1.0f, 4.0f);
    if (y < 0.0f) y += 4.0f;
    return (y < 2.0f) ? (y - 1.0f) : (3.0f - y);
}

float waveOf(uint8_t wave, float ph, float pw) {
    ph -= floorf(ph);
    switch (wave) {
        case 0: return 2.0f * ph - 1.0f;                                          // SAW
        case 1: return (ph < pw) ? 1.0f : -1.0f;                                  // SQUARE
        case 2: return (ph < 0.5f) ? (4.0f * ph - 1.0f) : (3.0f - 4.0f * ph);     // TRIANGLE
        default: return sinf(kTwoPi * ph);                                        // SINE
    }
}

float driveOf(float x, float d) {
    if (d <= 0.0f) return x;
    float g = 1.0f + 6.0f * d;
    return tanhf(x * g) / tanhf(g);
}

float synthEnv(const SynthView& s, float tMs) {
    if (tMs < s.attackMs) return tMs / fmaxf(0.001f, s.attackMs);
    float u = (tMs - s.attackMs) / fmaxf(1.0f, s.decayMs);
    return (u >= 1.0f) ? 0.0f : expf(-4.6f * u) * (1.0f - u * u * u);  // ~-40 dB at DECAY, 0 after it
}

float synthWave(const SynthView& s, int16_t i, float tMs) {
    const float t = tMs * 0.001f;
    const float f = s.noteHz;
    float y = 0.0f;
    switch (s.engine) {
        case SY_KICK:
        case SY_TOM: {
            // pitch sweep: f(t) = f0 (1 + 8 SWEEP e^(-t / tau)); phase is its integral
            const float f0 = f * ((s.engine == SY_KICK) ? 0.25f : 0.5f);
            const float tau = 0.002f + s.b * 0.1f;
            const float ph = f0 * t + f0 * 8.0f * s.a * tau * (1.0f - expf(-t / tau));
            y = sinf(kTwoPi * ph);
            if (s.engine == SY_KICK) {
                y += s.c * hashNoise(i) * expf(-tMs / 2.0f);   // CLICK
            } else {
                y = y * (1.0f - 0.5f * s.c) + s.c * smoothNoise((float)i * 0.7f);  // NOISE
            }
            y = driveOf(y, s.d);
        } break;
        case SY_SNARE: {
            const float f0 = f * 0.75f;
            const float tau = 0.01f;
            const float ph = f0 * t + f0 * 4.0f * s.d * tau * (1.0f - expf(-t / tau));
            const float body = sinf(kTwoPi * ph);
            const float noise = smoothNoise((float)i * (0.3f + 1.7f * s.c));     // COLOR: brighter = denser
            y = s.a * body + (1.0f - s.a) * (0.3f + 0.7f * s.b) * noise;         // TONE, SNAP
        } break;
        case SY_HAT: {
            static const float r[6] = {2.0f, 3.0f, 4.16f, 5.43f, 6.79f, 8.21f};
            float m = 0.0f;
            for (uint8_t k = 0; k < 6; k++) m += waveOf(1, f * r[k] * t, 0.5f);
            m *= (1.0f / 6.0f);
            const float noise = hashNoise(i);
            y = s.a * m + (1.0f - s.a) * noise;                                  // METAL
            y = y * (0.4f + 0.6f * s.b) + s.c * 0.5f * sinf(kTwoPi * f * 8.0f * t); // COLOR, RESONANCE
            y = driveOf(y, s.d);
        } break;
        case SY_CLAP: {
            // 3 short bursts SPREAD apart, then a TAIL
            const float gap = 4.0f + s.a * 20.0f;
            float burst = 0.0f;
            for (uint8_t k = 0; k < 3; k++) {
                float dt = tMs - gap * (float)k;
                if (dt >= 0.0f) burst = fmaxf(burst, expf(-dt / 3.0f));
            }
            float tail = (tMs >= 2.0f * gap) ? s.c : 0.0f;
            float noise = smoothNoise((float)i * (0.3f + 1.7f * s.b));
            y = noise * fmaxf(burst, tail);
            y = driveOf(y, s.d);
        } break;
        case SY_ANALOG: {
            const uint8_t wave = (uint8_t)s.a;
            const float pw = 0.5f - 0.45f * s.b;
            float o1 = waveOf(wave, f * t, pw);
            float o2 = waveOf(wave, f * powf(2.0f, s.d / 1200.0f) * t, pw);
            float o = 0.5f * (o1 + o2);
            if (wave != 1) o = (1.0f - s.b) * o + s.b * foldUnit(o * (1.0f + 3.0f * s.b));  // SHAPE: wavefold
            y = (1.0f - 0.5f * s.c) * o + 0.5f * s.c * waveOf(1, 0.5f * f * t, 0.5f);       // SUB
        } break;
        case SY_FM: {
            const float e = synthEnv(s, tMs);
            const float index = s.b * 5.0f * ((1.0f - s.d) + s.d * e);
            const float mph = kTwoPi * s.a * f * t;
            const float mod = sinf(mph + s.c * 1.5f * sinf(mph));
            y = sinf(kTwoPi * f * t + index * mod);
        } break;
        case SY_AM: {
            const float car = waveOf((uint8_t)s.c, f * t, 0.5f);
            const float mod = sinf(kTwoPi * s.a * f * t);
            y = car * ((1.0f - s.b) + s.b * mod);
            y = (1.0f - 0.5f * s.d) * y + 0.5f * s.d * waveOf(1, 0.5f * f * t, 0.5f);
        } break;
        case SY_FOLD: {
            const float e = synthEnv(s, tMs);
            const float gain = 1.0f + 6.0f * s.a * ((1.0f - s.d) + s.d * e);
            y = foldUnit((sinf(kTwoPi * f * t) + s.b) * gain);
            y = (1.0f - 0.5f * s.c) * y + 0.5f * s.c * waveOf(1, 0.5f * f * t, 0.5f);
        } break;
        case SY_PLUCK: {
            // Karplus-Strong look: one noise period repeated, quieter and smoother every period
            const float periods = f * t;
            const float n = floorf(periods);
            const float phase = periods - n;
            const float points = 4.0f + 28.0f * s.b * powf(1.0f - 0.6f * s.a, n);
            const float string = smoothNoise(phase * points) * powf(1.0f - 0.5f * s.a, n);
            y = (1.0f - s.c) * string + s.c * sinf(kTwoPi * phase);
            y += s.d * hashNoise(i) * expf(-periods * 1.5f);
        } break;
        default:
            break;
    }
    return clampf(y, -1.0f, 1.0f);
}

}  // namespace

void SynthGraph::axes(const View& v, Axes& a) const {
    addPercentGrid(a);
    const uint16_t w = synthView(v).windowMs;
    if (w > 0) addTimeRuler(a, (int16_t)w, (int16_t)(w / 5));
}

uint8_t SynthGraph::info(const View& v, char items[kInfoItems][kInfoItemLen]) const {
    uint8_t n = 0;
    snprintf(items[n++], kInfoItemLen, "%s", (synthView(v).engine >= SY_ANALOG) ? "MELODIC" : "DRUM");  // TYPE (2026-11-27, user decision)
    snprintf(items[n++], kInfoItemLen, "%s", v.name1);  // engine
    snprintf(items[n++], kInfoItemLen, "%s", v.name2);  // note
    return n;
}

// time ruler follows the window
bool SynthGraph::needsReopen(const View& drawn, const View& v) const { return synthView(drawn).windowMs != synthView(v).windowMs; }

void SynthGraph::begin(Composer& c, const View& v) const {
    const SynthView& s = synthView(v);
    c.f[0] = (s.windowMs > 0) ? (float)s.windowMs : (8000.0f / fmaxf(1.0f, s.noteHz));
    c.f[1] = (float)(kGraphY1 - kGraphCY);
    if (s.attackMs <= c.f[0]) {
        int16_t x = kGraphX0 + roundi(s.attackMs / c.f[0] * (float)kGraphW);
        c.addNode(x, kGraphCY - roundi(s.level * c.f[1]), kMagenta);
    }
}

void SynthGraph::column(Composer& c, const View& v, int16_t i) const {
    c.grid(i);
    const SynthView& s = synthView(v);
    const float tMs = (float)i / (float)kGraphW * c.f[0];
    const float e = synthEnv(s, tMs);
    const int16_t y = kGraphCY - roundi(synthWave(s, i, tMs) * e * s.level * c.f[1]);
    if (y != kGraphCY) c.rows((y < kGraphCY) ? y + 1 : kGraphCY, (y < kGraphCY) ? kGraphCY : y - 1, kCyanDark);
    c.span(0, y, kWhite);
    c.span(1, (tMs <= s.attackMs + s.decayMs) ? (int16_t)(kGraphCY - roundi(e * s.level * c.f[1])) : (int16_t)-1, kMagenta);  // ends with the decay
}

}  // namespace panel
