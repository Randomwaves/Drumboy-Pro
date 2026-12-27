#include "IoGraph.h"

#include <stdio.h>
#include <string.h>

// Ports of docs/synthgirl/fx-views.js (FIO, EIO, XIO, RIO). Each view's sound is simulated once into a cache slot as
// one y per graph column (bytes, y - kComposeY0); column() only reads the slot. Composer scratch: f 15 = cache slot;
// FILTER f 0 fc, 2 mix, flag 0 one-pole, bq 0 / 1 the response; EQ bq 0-5 the bands.

#ifndef IO_GRAPH_SECTION
#define IO_GRAPH_SECTION __attribute__((section(".RAM_D2")))
#endif

namespace panel {

const FilterIoGraph filterIoGraph;
const EqIoGraph eqIoGraph;
const EffectIoGraph effectIoGraph;
const ReverbIoGraph reverbIoGraph;
const MixerIoGraph mixerIoGraph;

namespace {

const Color kGray25 = 0x4208;
const int16_t kT = kGraphY0;
const int16_t kB = kGraphY1;
const int16_t kYC = kGraphCY;
const float kAmp = 93.0f;          // +-1 = top / bottom bound
const float kTestHz = 220.0f;      // SAW A3
const uint16_t kMaxPeriodSamples = 512;

/* Cache --------------------------------------------------------------------*/

const uint8_t kArrays = 8;

struct Slot {
    View view;
    uint8_t y[kArrays][kColumns];
};

IO_GRAPH_SECTION Slot slots[2];
bool slotValid[2] = {false, false};
uint8_t slotLast = 0;

typedef void (*FillFn)(const View& v, Slot& s);

// The slot of v, simulated when it is not cached. Old and new view of one update end up in different slots.
uint8_t slotFor(const View& v, FillFn fill) {
    for (uint8_t k = 0; k < 2; k++) {
        if (slotValid[k] && (memcmp(&slots[k].view, &v, sizeof(View)) == 0)) {
            slotLast = k;
            return k;
        }
    }
    const uint8_t k = (uint8_t)(slotLast ^ 1u);
    slotValid[k] = false;
    fill(v, slots[k]);
    memcpy(&slots[k].view, &v, sizeof(View));
    slotValid[k] = true;
    slotLast = k;
    return k;
}

inline const Slot& slotOf(const Composer& c) { return slots[(c.f[15] > 0.5f) ? 1 : 0]; }

inline uint8_t yByte(float v, int16_t yc, float a) { return (uint8_t)(clampi(roundi((float)yc - v * a), kT, kB) - kComposeY0); }
inline int16_t yAt(const uint8_t* row, int16_t i) { return (int16_t)(row[i] + kComposeY0); }

// mean of +-r columns (fewer burrs on dense tails, user 2026-12-19)
int16_t ySmooth(const uint8_t* row, int16_t i, int16_t r) {
    int32_t sum = 0, n = 0;
    for (int16_t k = i - r; k <= i + r; k++) {
        if ((k < 0) || (k >= kColumns)) continue;
        sum += row[k];
        n++;
    }
    return (int16_t)(roundi((float)sum / (float)n) + kComposeY0);
}

// 1 px curve from the previous column's y (a < 0: none), as Composer::span
void link(Composer& c, int16_t a, int16_t y, Color col) {
    if (y < 0) return;
    if (a < 0) c.rows(y, y, col);
    else if (y > a) c.rows(a + 1, y, col);
    else if (y < a) c.rows(y, a - 1, col);
    else c.rows(y, y, col);
}

// CYAN_DARK between the center line and a line sample (as ioOut, few samples)
void fillToCenter(Composer& c, int16_t y, int16_t yc) {
    if (y < yc) c.rows(y + 1, yc, kCyanDark);
    else if (y > yc) c.rows(yc, y - 1, kCyanDark);
}

// samples a .. b - 1 of n in graph column i (as ioCols)
inline void binOf(int16_t i, int32_t n, int32_t& a, int32_t& b) {
    a = (int32_t)floorf((float)i / (float)kColumns * (float)n);
    b = (int32_t)floorf((float)(i + 1) / (float)kColumns * (float)n);
    if (b < a + 1) b = a + 1;
}

/* Test sound ---------------------------------------------------------------*/

const uint16_t kSawLen = 512;
float sawTable[kSawLen];
bool sawReady = false;

// band-limited SAW, 60 harmonics, one period
float saw(float ph) {
    if (!sawReady) {
        for (uint16_t i = 0; i < kSawLen; i++) {
            float s = 0.0f;
            for (uint8_t k = 1; k <= 60; k++) s += sinf(kTwoPi * (float)k * (float)i / (float)kSawLen) / (float)k * (1.0f - (float)k / 61.0f);
            sawTable[i] = s * 0.45f;
        }
        sawReady = true;
    }
    const float p = (ph - floorf(ph)) * (float)kSawLen;
    const uint16_t i = (uint16_t)p;
    const float f = p - (float)i;
    const float a = sawTable[i & (kSawLen - 1)], b = sawTable[(i + 1) & (kSawLen - 1)];
    return a + (b - a) * f;
}

struct BqRun {
    Biquad c;
    float x1, x2, y1, y2;
    void set(const Biquad& q) {
        c = q;
        x1 = x2 = y1 = y2 = 0.0f;
    }
    float run(float x) {
        const float y = c.b0 * x + c.b1 * x1 + c.b2 * x2 - c.a1 * y1 - c.a2 * y2;
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
        return y;
    }
};

uint32_t rndSeed = 7;
float rnd() {
    rndSeed = (uint32_t)(((uint64_t)rndSeed * 16807u) % 2147483647u);
    return (float)rndSeed / 2147483647.0f * 2.0f - 1.0f;
}

// "200" / "1.5K" / "2K"
void fmtShort(char* out, size_t n, float f) {
    if (f < 1000.0f) {
        snprintf(out, n, "%d", (int)roundi(f));
        return;
    }
    const uint16_t t = (uint16_t)clampf(floorf(f / 100.0f + 0.5f), 10.0f, 999.0f);
    if ((t % 10) == 0) snprintf(out, n, "%uK", (unsigned)(t / 10));
    else snprintf(out, n, "%u.%uK", (unsigned)(t / 10), (unsigned)(t % 10));
}

/* FILTER -------------------------------------------------------------------*/

// y of a dB value of the response (+18 top .. -48 bottom)
inline int16_t filterDbY(float db) { return roundi((float)kB - clampf((db + 48.0f) / 66.0f, 0.0f, 1.0f) * (float)kGraphH); }

void fillFilter(const View& v, Slot& s) {
    const FilterIoView& f = filterIoView(v);
    const bool bw = (f.type == FILTER_BP) || (f.type == FILTER_BS);
    const bool onePole = (f.slope == 0) && !bw;
    const float per = kSampleRate / kTestHz;
    const int32_t N = roundi(per * 2.0f), W0 = roundi(per * 12.0f);
    const float ap = 1.0f - expf(-kTwoPi * f.fc / kSampleRate);
    BqRun st[2];
    uint8_t nst = 0;
    if (!onePole) {
        st[nst++].set(filterBiquad(f.type, f.fc, bw ? fmaxf(0.5f, f.q * 0.5f) * ((f.slope == 0) ? 0.5f : 1.0f) : f.q));
        if (f.slope == 2) st[nst++].set(filterBiquad(f.type, f.fc, bw ? fmaxf(0.5f, f.q * 0.5f) : 0.707f));
    }
    const float g = 1.0f + 4.0f * f.drive, tg = tanhf(g), a = kAmp * 0.5f;  // +-1 at half height: RESONANCE peaks stay inside
    uint8_t inY[kMaxPeriodSamples], outY[kMaxPeriodSamples];
    float yp = 0.0f;
    for (int32_t n = 0; n < W0 + N; n++) {
        const float x = saw((float)n / per);
        float y = (f.drive > 0.0f) ? tanhf(x * g) / tg : x;
        if (onePole) {
            yp += ap * (y - yp);
            y = (f.type == FILTER_HP) ? (y - yp) : yp;
        } else {
            for (uint8_t k = 0; k < nst; k++) y = st[k].run(y);
        }
        y = f.active ? (1.0f - f.mix) * x + f.mix * y : x;
        if (n >= W0) {
            inY[n - W0] = yByte(x, kYC, a);
            outY[n - W0] = yByte(y, kYC, a);
        }
    }
    for (int16_t i = 0; i < kColumns; i++) {
        const int32_t m = roundi((float)i / (float)kGraphW * (float)(N - 1));
        s.y[0][i] = inY[m];
        s.y[1][i] = outY[m];
    }
}

}  // namespace

void FilterIoGraph::axes(const View& v, Axes& a) const {
    (void)v;
    addRight(a, filterDbY(18.0f), "+18", true);  // top and bottom bound dotted
    addRight(a, filterDbY(0.0f), "0", false);
    addRight(a, filterDbY(-24.0f), "-24", false);
    addRight(a, filterDbY(-48.0f), "-48", true);
    addFreqRuler(a);
}

uint8_t FilterIoGraph::info(const View& v, char items[kInfoItems][kInfoItemLen]) const {
    uint8_t n = 0;
    snprintf(items[n++], kInfoItemLen, "%s", v.name1);
    fmtHz(items[n++], kInfoItemLen, filterIoView(v).fc);
    return n;
}

void FilterIoGraph::begin(Composer& c, const View& v) const {
    const FilterIoView& f = filterIoView(v);
    const bool bw = (f.type == FILTER_BP) || (f.type == FILTER_BS);
    c.flag[0] = (f.slope == 0) && !bw;
    c.f[0] = f.fc;
    c.f[2] = f.mix;
    c.bq[0] = c.bq[1] = kIdentity;
    if (!c.flag[0]) {
        c.bq[0] = filterBiquad(f.type, f.fc, bw ? fmaxf(0.5f, f.q * 0.5f) * ((f.slope == 0) ? 0.5f : 1.0f) : f.q);
        if (f.slope == 2) c.bq[1] = filterBiquad(f.type, f.fc, bw ? fmaxf(0.5f, f.q * 0.5f) : 0.707f);
    }
    c.f[15] = (float)slotFor(v, fillFilter);
}

void FilterIoGraph::column(Composer& c, const View& v, int16_t i) const {
    const FilterIoView& f = filterIoView(v);
    // background: the frequency response (as FilterGraph), GRAY_35 curve only
    float re, im;
    if (c.flag[0]) {
        const float r = colFreq[i] / c.f[0], d = 1.0f + r * r;
        if (f.type == FILTER_HP) {
            re = (r * r) / d;
            im = r / d;
        } else {
            re = 1.0f / d;
            im = -r / d;
        }
    } else {
        biquadAt(c.bq[0], i, re, im);
        if (f.slope == 2) {
            float re2, im2;
            biquadAt(c.bq[1], i, re2, im2);
            const float t = re * re2 - im * im2;
            im = re * im2 + im * re2;
            re = t;
        }
    }
    re = (1.0f - c.f[2]) + c.f[2] * re;
    im = c.f[2] * im;
    c.span(0, filterDbY(10.0f * log10f(re * re + im * im + 1.0e-18f)), kGray35);
    c.grid(i);
    const Slot& s = slotOf(c);
    const int16_t yo = yAt(s.y[1], i);
    if (f.active) fillToCenter(c, yo, kYC);
    c.span(1, yAt(s.y[0], i), kGray50);
    c.span(2, yo, f.active ? kWhite : kGray50);
}

/* EQ -----------------------------------------------------------------------*/

namespace {

inline int16_t eqDbY(float db) { return dbToY(db, 12.0f, -54.0f); }

// program-like spectrum going in: low roll-off under 60 Hz, -4 dB / octave above 150 Hz, top roll-off over 12 kHz
float eqSpectrumDb(float f) {
    const float l = log2f(f);
    float d = -16.0f;
    if (f < 60.0f) d -= 10.0f * log2f(60.0f / f);
    if (f > 150.0f) d -= 4.0f * log2f(f / 150.0f);
    if (f > 12000.0f) d -= 14.0f * log2f(f / 12000.0f);
    return d + 2.5f * sinf(l * 2.3f) + 1.2f * sinf(l * 5.1f + 1.0f);
}

float biquadDbAtFreq(const Biquad& q, float f) {
    const float w = kTwoPi * f / kSampleRate, c = cosf(w), s = sinf(w), c2 = 2.0f * c * c - 1.0f, s2 = 2.0f * s * c;
    const float nr = q.b0 + q.b1 * c + q.b2 * c2, ni = -(q.b1 * s + q.b2 * s2);
    const float dr = 1.0f + q.a1 * c + q.a2 * c2, di = -(q.a1 * s + q.a2 * s2);
    return 10.0f * log10f((nr * nr + ni * ni) / (dr * dr + di * di) + 1.0e-18f);
}

void fmtGain(char* out, size_t n, const char* name, float db) {
    const int32_t g = (int32_t)floorf(db + 0.5f);
    if (g == 0) snprintf(out, n, "%s 00 DB", name);
    else snprintf(out, n, "%s %c%02d DB", name, (g > 0) ? '+' : '-', (int)((g > 0) ? g : -g));
}

}  // namespace

void EqIoGraph::axes(const View& v, Axes& a) const {
    (void)v;
    static const int8_t dbs[] = {12, 0, -18, -36, -54};
    addDbGrid(a, 12.0f, -54.0f, dbs, 5);
    addFreqRuler(a);
}

uint8_t EqIoGraph::info(const View& v, char items[kInfoItems][kInfoItemLen]) const {
    fmtGain(items[0], kInfoItemLen, "LO", v.eq.gainDb[0]);
    fmtGain(items[1], kInfoItemLen, "HI", v.eq.gainDb[1]);
    return 2;
}

void EqIoGraph::begin(Composer& c, const View& v) const {
    const EqView& e = v.eq;
    for (uint8_t b = 0; b < 6; b++) c.bq[b] = eqBiquad(e.band[b], e.freq[b], e.q[b], e.gainDb[b]);
    for (uint8_t b = 0; b < 6; b++) {
        float g = 0.0f;
        if (e.active) {
            for (uint8_t k = 0; k < 6; k++) g += biquadDbAtFreq(c.bq[k], e.freq[b]);
        }
        c.addNode(freqToX(e.freq[b]), eqDbY(g), e.active ? kCyan : kGray50);
    }
}

void EqIoGraph::column(Composer& c, const View& v, int16_t i) const {
    const bool on = v.eq.active;
    float g = 0.0f;
    if (on) {
        for (uint8_t k = 0; k < 6; k++) g += biquadDbAt(c.bq[k], i);
    }
    const float a = eqSpectrumDb(colFreq[i]);
    const int16_t yo = eqDbY(a + g);
    if (on && (yo < kB)) c.rows(yo + 1, kB, kCyanDark);
    c.grid(i);
    c.span(0, eqDbY(a), kGray50);
    c.span(1, yo, on ? kWhite : kGray50);
    // the EQ curve: WHITE over a CYAN_DARK fill to 0 dB, as the spectrum (user 2026-12-19)
    const int16_t ye = eqDbY(g), y0 = eqDbY(0.0f);
    if (on) {
        if (ye < y0) c.rows(ye + 1, y0, kCyanDark);
        else if (ye > y0) c.rows(y0 + 1, ye, kCyanDark);
    }
    c.span(2, ye, on ? kWhite : kGray50);
}

/* EFFECT -------------------------------------------------------------------*/

namespace {

// DELAY graph length: room for ~6 repeats
int16_t ioDelayWindowMs(float ms) {
    if (ms * 6.0f <= 1000.0f) return 1000;
    if (ms * 6.0f <= 2000.0f) return 2000;
    return 4000;
}

// DELAY: a short note at 0 and its echoes; dense: min / max per column (rows 0 / 1 in, 2 / 3 out)
float delayBurst(float t, float len) {
    if ((t < 0.0f) || (t > len * 2.0f)) return 0.0f;
    return sinf(t * 0.9f) * expf(-t / len * 3.0f) * ((t < 3.0f) ? t / 3.0f : 1.0f);
}

void fillDelay(const View& v, Slot& s) {
    const EffectView& e = v.effect;
    const float ms = fmaxf(1.0f, e.a), L = (float)ioDelayWindowMs(e.a), B0 = fminf(150.0f, ms * 0.6f);
    const int32_t n = (int32_t)kGraphW * 8;
    float lev[16], len[16];
    uint8_t echoes = 0;
    for (uint8_t k = 1; (k < 16) && ((float)k * ms < L); k++) {
        len[k] = B0 * powf(1.0f + e.d * 0.6f, (float)k);
        lev[k] = e.b * powf(e.c, (float)(k - 1)) * sqrtf(B0 / len[k]);
        echoes = k;
    }
    int32_t j = 0;
    for (int16_t i = 0; i < kColumns; i++) {
        int32_t a, b;
        binOf(i, n, a, b);
        float inLo = 1e9f, inHi = -1e9f, outLo = 1e9f, outHi = -1e9f;
        for (j = a; (j < b) && (j < n); j++) {
            const float t = (float)j / (float)n * L, x = delayBurst(t, B0);
            float w = 0.0f;
            for (uint8_t k = 1; k <= echoes; k++) w += lev[k] * delayBurst(t - (float)k * ms, len[k]);
            const float y = e.active ? (1.0f - e.mix) * x + e.mix * w * 1.6f : x;
            inLo = fminf(inLo, x);
            inHi = fmaxf(inHi, x);
            outLo = fminf(outLo, y);
            outHi = fmaxf(outHi, y);
        }
        if (inLo > inHi) inLo = inHi = outLo = outHi = 0.0f;
        s.y[0][i] = yByte(inHi, kYC, kAmp);
        s.y[1][i] = yByte(inLo, kYC, kAmp);
        s.y[2][i] = yByte(outHi, kYC, kAmp);
        s.y[3][i] = yByte(outLo, kYC, kAmp);
    }
}

// CHORUS / FLANGER / PHASER: 2 periods of the SAW at the middle of the LFO swing (rows 0 in, 1 out) and at its two
// ends (rows 4 / 5, GRAY_35 ghosts)
const uint16_t kRingLen = 2560;  // > CHORUS TIME 50 ms + DEPTH 5 ms
int16_t ring[kRingLen];

void modTrace(const EffectView& e, float lfo, uint8_t* inY, uint8_t* outY, int32_t N, int32_t W0, float per) {
    if ((e.type == FX_CHORUS) || (e.type == FX_FLANGER)) {
        const float dms = (e.type == FX_CHORUS) ? (e.a + e.d * 5.0f * lfo) : fmaxf(0.1f, e.a * (1.0f + e.d * 0.9f * lfo));
        const float D = clampf(dms / 1000.0f * kSampleRate, 1.0f, (float)(kRingLen - 2)), fb = clampf(e.b, -0.95f, 0.95f);
        memset(ring, 0, sizeof(ring));
        const float kScale = 2048.0f;
        for (int32_t n = 0; n < W0 + N; n++) {
            const float x = saw((float)n / per), k = (float)n - D;
            const int32_t k0 = (int32_t)floorf(k);
            const float fr = k - (float)k0;
            float dl = 0.0f;
            if (k0 >= 1) dl = ((float)ring[k0 % kRingLen] * (1.0f - fr) + (float)ring[(k0 + 1) % kRingLen] * fr) / kScale;
            ring[n % kRingLen] = (int16_t)clampf((x + fb * dl) * kScale, -32767.0f, 32767.0f);
            const float out = e.active ? (1.0f - e.mix) * x + e.mix * 0.5f * (x + dl) * (1.0f - 0.5f * fabsf(fb)) : x;
            if (n >= W0) {
                if (inY != nullptr) inY[n - W0] = yByte(x, kYC, kAmp);
                outY[n - W0] = yByte(out, kYC, kAmp);
            }
        }
        return;
    }
    const float lo = fmaxf(20.0f, e.a), hi = fmaxf(20.0f, e.b);
    const float fc = lo * powf(hi / lo, (lfo + 1.0f) * 0.5f), tn = tanf(kPi * fc / kSampleRate), k = (1.0f - tn) / (1.0f + tn), fb = e.d * 0.7f;
    float z[4] = {0.0f, 0.0f, 0.0f, 0.0f}, yl = 0.0f;
    for (int32_t n = 0; n < W0 + N; n++) {
        const float x = saw((float)n / per);
        float u = x + fb * yl;
        for (uint8_t s2 = 0; s2 < 4; s2++) {
            const float y = -k * u + z[s2];
            z[s2] = u + k * y;
            u = y;
        }
        yl = u;
        const float out = e.active ? (1.0f - e.mix) * x + e.mix * 0.5f * (x + u) : x;
        if (n >= W0) {
            if (inY != nullptr) inY[n - W0] = yByte(x, kYC, kAmp);
            outY[n - W0] = yByte(out, kYC, kAmp);
        }
    }
}

void fillMod(const View& v, Slot& s) {
    const EffectView& e = v.effect;
    const float per = kSampleRate / kTestHz;
    const int32_t N = roundi(per * 2.0f), W0 = roundi(per * 16.0f);
    uint8_t inY[kMaxPeriodSamples], outY[kMaxPeriodSamples], gA[kMaxPeriodSamples], gB[kMaxPeriodSamples];
    modTrace(e, 0.0f, inY, outY, N, W0, per);
    modTrace(e, 1.0f, nullptr, gA, N, W0, per);
    modTrace(e, -1.0f, nullptr, gB, N, W0, per);
    for (int16_t i = 0; i < kColumns; i++) {
        const int32_t m = roundi((float)i / (float)kGraphW * (float)(N - 1));
        int32_t a, b;
        binOf(i, N, a, b);
        s.y[0][i] = inY[m];
        s.y[1][i] = outY[m];
        s.y[4][i] = gA[a];
        s.y[5][i] = gB[a];
    }
}

void fillEffect(const View& v, Slot& s) {
    if (v.effect.type == FX_DELAY) fillDelay(v, s);
    else fillMod(v, s);
}

}  // namespace

void EffectIoGraph::axes(const View& v, Axes& a) const {
    addRight(a, kT, "+1", false);
    addRight(a, kYC, "0", false);
    addRight(a, kB, "-1", false);
    if (v.effect.type == FX_DELAY) {
        const int16_t w = ioDelayWindowMs(v.effect.a);
        addTimeRuler(a, w, (int16_t)(w / 4));
    }
}

uint8_t EffectIoGraph::info(const View& v, char items[kInfoItems][kInfoItemLen]) const {
    const EffectView& e = v.effect;
    snprintf(items[0], kInfoItemLen, "%s", v.name1);
    char a[12], b[12];
    switch (e.type) {
        case FX_DELAY: snprintf(items[1], kInfoItemLen, "%d MS", (int)roundi(e.a)); break;
        case FX_PHASER:
            fmtShort(a, sizeof(a), e.a);
            fmtShort(b, sizeof(b), e.b);
            snprintf(items[1], kInfoItemLen, "SWEEP %s-%s", a, b);
            break;
        default:
            fmt1(a, sizeof(a), e.a, false);
            snprintf(items[1], kInfoItemLen, "%s MS", a);
            break;
    }
    return 2;
}

bool EffectIoGraph::needsReopen(const View& drawn, const View& v) const {
    if (drawn.effect.type != v.effect.type) return true;
    return (v.effect.type == FX_DELAY) && (ioDelayWindowMs(drawn.effect.a) != ioDelayWindowMs(v.effect.a));  // time ruler
}

void EffectIoGraph::begin(Composer& c, const View& v) const { c.f[15] = (float)slotFor(v, fillEffect); }

void EffectIoGraph::column(Composer& c, const View& v, int16_t i) const {
    const bool on = v.effect.active;
    if ((i % kGridStep) == 0) {
        c.dot((kT + kYC + 1) / 2, kGray15);
        c.dot((kYC + kB + 1) / 2, kGray15);
        c.dot(kYC, kGray25);
        c.dot(kT, kGray35);
        c.dot(kB, kGray35);
    }
    const Slot& s = slotOf(c);
    const Color line = on ? kWhite : kGray50;
    if (v.effect.type == FX_DELAY) {
        const int16_t oh = ySmooth(s.y[2], i, 3), ol = ySmooth(s.y[3], i, 3);
        if (on && (ol > oh)) c.rows(oh, ol, kCyanDark);
        c.span(0, ySmooth(s.y[0], i, 3), kGray50);
        c.span(1, ySmooth(s.y[1], i, 3), kGray50);
        c.span(2, oh, line);
        c.span(3, ol, line);
        return;
    }
    if (on) {
        c.span(4, yAt(s.y[4], i), kGray35);
        c.span(5, yAt(s.y[5], i), kGray35);
    }
    const int16_t yo = yAt(s.y[1], i);
    if (on) fillToCenter(c, yo, kYC);
    c.span(0, yAt(s.y[0], i), kGray50);
    c.span(1, yo, line);
}

/* REVERB -------------------------------------------------------------------*/

namespace {

const float kReverbLenMs = 3000.0f;
const int16_t kLaneY[2] = {238, 332};
const float kLaneA = 44.0f;

// RT60 as the reverb engine of both products (reverbRt60 in Global.h): comb feedback 0.70 + 0.15 SIZE + 0.13 DECAY at the
// mean comb length (1378 samples at 44.1 kHz): 0.6 s at 0 / 0 .. 10.7 s at 1 / 1
inline float reverbRtMs(const ReverbIoView& r) {
    const float g = 0.70f + 0.15f * r.size + 0.13f * r.decay;
    return -3000.0f * 1378.0f / (44100.0f * log10f(g));
}
inline float reverbTailStartMs(const ReverbIoView& r) { return r.predelayMs + 20.0f + r.size * 60.0f; }

// level in dB: 0 at the lane edge, -60 at its middle line
inline float laneDb(float x) {
    const float m = fabsf(x);
    if (m <= 1.0e-3f) return 0.0f;
    const float d = clampf(1.0f + 20.0f * log10f(m) / 60.0f, 0.0f, 1.0f);
    return (x < 0.0f) ? -d : d;
}

// a short click at 0 and the stereo tail, L lane (rows 0-3) over R lane (rows 4-7): in hi / lo, out hi / lo
void fillReverb(const View& v, Slot& s) {
    const ReverbIoView& r = reverbIoView(v);
    const float rt = reverbRtMs(r), t0 = reverbTailStartMs(r), sur = r.surround;
    const int32_t n = (int32_t)kGraphW * 12;
    float er[6];
    for (uint8_t k = 0; k < 6; k++) er[k] = r.predelayMs + (float)k * (8.0f + r.size * 30.0f) * (1.0f + 0.3f * sinf((float)k * 2.1f));
    for (uint8_t li = 0; li < 2; li++) {
        rndSeed = 11;
        const int16_t yc = kLaneY[li];
        uint8_t* row = &s.y[li * 4][0];
        for (int16_t i = 0; i < kColumns; i++) {
            int32_t a, b;
            binOf(i, n, a, b);
            float inLo = 1e9f, inHi = -1e9f, outLo = 1e9f, outHi = -1e9f;
            for (int32_t j = a; (j < b) && (j < n); j++) {
                const float tm = (float)j / (float)n * kReverbLenMs, x = (tm < 6.0f) ? sinf(tm * 1.4f) * (1.0f - tm / 6.0f) : 0.0f;
                float w = 0.0f;
                for (uint8_t k = 0; k < 6; k++) {
                    const float off = li ? (sur * ((k % 2) ? 6.0f : -4.0f)) : 0.0f, d = tm - er[k] - off;
                    if ((d >= 0.0f) && (d < 3.0f)) w += (0.7f - 0.08f * (float)k) * (1.0f - d / 3.0f) * sinf(d * 2.0f) * (((k % 2) && li) ? (1.0f - sur * 0.6f) : 1.0f);
                }
                if (tm >= t0) {
                    const float a1 = expf(-3.0f * 2.302585f * (tm - t0) / rt), nA = rnd(), nB = rnd();
                    w += 0.6f * a1 * (li ? (1.0f - sur) * nA + sur * nB : nA);
                }
                const float iv = laneDb(x), ov = r.active ? laneDb(x + r.mix * w * 1.4f) : iv;  // send / return: MIX = return level
                inLo = fminf(inLo, iv);
                inHi = fmaxf(inHi, iv);
                outLo = fminf(outLo, ov);
                outHi = fmaxf(outHi, ov);
            }
            if (inLo > inHi) inLo = inHi = outLo = outHi = 0.0f;
            row[0 * kColumns + i] = yByte(inHi, yc, kLaneA);
            row[1 * kColumns + i] = yByte(inLo, yc, kLaneA);
            row[2 * kColumns + i] = yByte(outHi, yc, kLaneA);
            row[3 * kColumns + i] = yByte(outLo, yc, kLaneA);
        }
    }
}

// MAGENTA: the treble decay (DAMPING), -1 = none in this column
int16_t reverbDecayY(const ReverbIoView& r, uint8_t li, int16_t i) {
    if (i < 0) return -1;
    const float tm = (float)i / (float)kGraphW * kReverbLenMs, t0 = reverbTailStartMs(r);
    if (tm < t0) return -1;
    const float rth = reverbRtMs(r) * (1.0f - r.damping * 0.75f), d = -60.0f * (tm - t0) / rth;
    if (d < -60.0f) return -1;
    return roundi((float)kLaneY[li] - kLaneA * (1.0f + d / 60.0f));
}

}  // namespace

void ReverbIoGraph::axes(const View& v, Axes& a) const {
    (void)v;
    addRight(a, kLaneY[0] - 44, "0", false);
    addRight(a, kLaneY[0], "L", false);
    addRight(a, kLaneY[1] - 44, "0", false);
    addRight(a, kLaneY[1], "R", false);
    addTimeRuler(a, (int16_t)kReverbLenMs, 500);
}

uint8_t ReverbIoGraph::info(const View& v, char items[kInfoItems][kInfoItemLen]) const {
    const ReverbIoView& r = reverbIoView(v);
    char t[16];
    const float rt = reverbRtMs(r) / 1000.0f;
    if (rt < 9.95f) fmt1(t, sizeof(t), rt, false);
    else snprintf(t, sizeof(t), "%d", (int)roundi(rt));
    snprintf(items[0], kInfoItemLen, "RT60 %s S", t);
    snprintf(items[1], kInfoItemLen, "PRE %d MS", (int)roundi(r.predelayMs));
    if (r.lowCutHz <= 0.0f) return 2;
    fmtHz(t, sizeof(t), r.lowCutHz);
    snprintf(items[2], kInfoItemLen, "CUT %s", t);  // as the shared REVERB panel
    return 3;
}

void ReverbIoGraph::begin(Composer& c, const View& v) const { c.f[15] = (float)slotFor(v, fillReverb); }

void ReverbIoGraph::column(Composer& c, const View& v, int16_t i) const {
    const ReverbIoView& r = reverbIoView(v);
    const Slot& s = slotOf(c);
    const Color line = r.active ? kWhite : kGray50;
    for (uint8_t li = 0; li < 2; li++) {
        const int16_t yc = kLaneY[li], a = (int16_t)kLaneA;
        if ((i % kGridStep) == 0) {
            c.dot(yc, kGray25);
            c.dot(yc - a, li ? kGray15 : kGray35);  // top of L and bottom of R: the graph bounds
            c.dot(yc + a, li ? kGray35 : kGray15);
        }
        const uint8_t* row = &s.y[li * 4][0];
        const int16_t oh = ySmooth(row + 2 * kColumns, i, 3), ol = ySmooth(row + 3 * kColumns, i, 3);
        if (r.active && (ol > oh)) c.rows(oh, ol, kCyanDark);
        for (uint8_t k = 0; k < 4; k++) {
            const uint8_t* rk = row + k * kColumns;
            link(c, (i > 0) ? ySmooth(rk, i - 1, 3) : -1, ySmooth(rk, i, 3), (k < 2) ? kGray50 : line);
        }
        if (r.active) link(c, reverbDecayY(r, li, i - 1), reverbDecayY(r, li, i), kMagenta);
    }
}

/* MIXER --------------------------------------------------------------------*/

namespace {

const float kMixerLenMs = 1000.0f;
const float kNote[3][3] = {{0.0f, 300.0f, -12.0f}, {330.0f, 650.0f, 0.0f}, {680.0f, 1000.0f, -6.0f}};  // start, end ms, dB

// level of the three notes (peak envelope): 4 ms attack, a slow fall to 60 %, 15 ms release
float mixerNoteLevel(float tm) {
    for (uint8_t k = 0; k < 3; k++) {
        const float t0 = kNote[k][0], t1 = kNote[k][1];
        if ((tm < t0) || (tm > t1)) continue;
        const float u = tm - t0, len = t1 - t0;
        return powf(10.0f, kNote[k][2] / 20.0f) * fminf(1.0f, u / 4.0f) * (0.6f + 0.4f * expf(-u / len * 2.5f)) * fminf(1.0f, (t1 - tm) / 15.0f);
    }
    return 0.0f;
}

inline float mixerGain(const MixerIoView& m) { return (m.mute || (m.masterDb < -90.0f)) ? 0.0f : powf(10.0f, m.masterDb / 20.0f); }
inline float mixerCeil(const MixerIoView& m) { return powf(10.0f, m.ceilDb / 20.0f); }

// per lane (L rows 0-2, R rows 3-5): in, out before the LIMITER, out; top of each (linear, the lane edge = 0 dBFS)
void fillMixer(const View& v, Slot& s) {
    const MixerIoView& m = mixerIoView(v);
    const float gM = mixerGain(m), c = mixerCeil(m);
    const int32_t n = (int32_t)kColumns * 4;
    const float rel = expf(-1.0f / ((float)n / kMixerLenMs * 60.0f));  // peak follower: instant attack, 60 ms release
    for (uint8_t li = 0; li < 2; li++) {
        const float gP = li ? m.gainR : m.gainL;
        const int16_t yc = kLaneY[li];
        uint8_t* row = &s.y[li * 3][0];
        float env = 0.0f;
        for (int16_t i = 0; i < kColumns; i++) {
            int32_t a, b;
            binOf(i, n, a, b);
            float in = 0.0f, raw = 0.0f, out = 0.0f;
            for (int32_t j = a; (j < b) && (j < n); j++) {
                const float x = mixerNoteLevel((float)j / (float)n * kMixerLenMs), o = x * gM * gP;
                env = fmaxf(o, env * rel);
                in = fmaxf(in, x);
                raw = fmaxf(raw, o);
                out = fmaxf(out, (env > c) ? o * c / env : o);
            }
            row[0 * kColumns + i] = yByte(fminf(in, 1.0f), yc, kLaneA);
            row[1 * kColumns + i] = yByte(fminf(raw, 1.0f), yc, kLaneA);
            row[2 * kColumns + i] = yByte(fminf(out, 1.0f), yc, kLaneA);
        }
    }
}

void fmtSigned2(char* t, size_t n, int v) { snprintf(t, n, "%c%02d", (v < 0) ? '-' : '+', (v < 0) ? -v : v); }

}  // namespace

void MixerIoGraph::axes(const View& v, Axes& a) const {
    (void)v;
    addRight(a, kLaneY[0] - 44, "0", false);
    addRight(a, kLaneY[0], "L", false);
    addRight(a, kLaneY[1] - 44, "0", false);
    addRight(a, kLaneY[1], "R", false);
    addTimeRuler(a, (int16_t)kMixerLenMs, 250);
}

uint8_t MixerIoGraph::info(const View& v, char items[kInfoItems][kInfoItemLen]) const {
    const MixerIoView& m = mixerIoView(v);
    uint8_t n = 0;
    char t[16];
    fmt1(t, sizeof(t), m.masterDb, true);
    if (m.mute) snprintf(items[n++], kInfoItemLen, "MUTE");
    else snprintf(items[n++], kInfoItemLen, "OUT %s DB", (m.masterDb < -90.0f) ? "--" : t);
    fmtSigned2(t, sizeof(t), (int)roundi(m.ceilDb));
    snprintf(items[n++], kInfoItemLen, "LIMIT %s DB", t);
    if (m.pan != 0) snprintf(items[n++], kInfoItemLen, "PAN %c%02d", (m.pan < 0) ? 'L' : 'R', (m.pan < 0) ? -m.pan : m.pan);
    return n;
}

void MixerIoGraph::begin(Composer& c, const View& v) const { c.f[15] = (float)slotFor(v, fillMixer); }

void MixerIoGraph::column(Composer& c, const View& v, int16_t i) const {
    const MixerIoView& m = mixerIoView(v);
    const Slot& s = slotOf(c);
    const bool on = mixerGain(m) > 0.0f;
    const float ceil = mixerCeil(m);
    for (uint8_t li = 0; li < 2; li++) {
        const int16_t yc = kLaneY[li], a = (int16_t)kLaneA;
        if ((i % kGridStep) == 0) {
            c.dot(yc, kGray25);
            c.dot(yc - a, li ? kGray15 : kGray35);  // top of L and bottom of R: the graph bounds
            c.dot(yc + a, li ? kGray35 : kGray15);
        }
        const uint8_t* row = &s.y[li * 3][0];
        const int16_t in = yAt(row, i), raw = yAt(row + kColumns, i), out = yAt(row + 2 * kColumns, i);
        const int16_t inP = (i > 0) ? yAt(row, i - 1) : -1, outP = (i > 0) ? yAt(row + 2 * kColumns, i - 1) : -1;
        if (on) {
            if (out < yc) c.rows(out, 2 * yc - out, kCyanDark);
            if (raw < out) {  // what the LIMITER took away
                c.rows(raw, out - 1, kGray25);
                c.rows(2 * yc - out + 1, 2 * yc - raw, kGray25);
            }
            if ((i % 4) == 0) {  // LIMITER ceiling, dashed
                c.dot(roundi((float)yc - kLaneA * ceil), kGray50);
                c.dot(roundi((float)yc + kLaneA * ceil), kGray50);
            }
        }
        link(c, inP, in, kGray50);
        link(c, (inP < 0) ? -1 : 2 * yc - inP, 2 * yc - in, kGray50);
        if (on) {
            link(c, outP, out, kWhite);
            link(c, (outP < 0) ? -1 : 2 * yc - outP, 2 * yc - out, kWhite);
        } else {
            c.rows(yc, yc, kGray50);
        }
    }
}

}  // namespace panel
