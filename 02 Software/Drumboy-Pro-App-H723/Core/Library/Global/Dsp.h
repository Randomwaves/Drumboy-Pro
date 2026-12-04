#ifndef __DSP_H
#define __DSP_H

// DSP building blocks of the audio path (UI_REDESIGN.md "DSP and RAM performance", PERFORMANCE_PLAN.md).
// Block processing: parameters are read and smoothed once per I2S block (32 samples) and ramped linearly
// inside the block; the inner loops have no parameter branches. State lives in DTCM, the audio-path code
// in ITCM (sections in STM32H723ZGTX_FLASH.ld, copied / cleared by the startup).

#include "Global.h"

// Placement in the tightly coupled memories. DTCM data is zero at boot (startup), so every
// object placed there must be plain data with an explicit init.
#define DSP_ITCM                                    __attribute__((section(".itcm_text"), noinline))
#define DSP_DTCM                                    __attribute__((section(".dtcm_bss")))

namespace dsp {

constexpr uint16_t kN                               = I2S_BLOCK_SIZE;
constexpr float kFs                                 = (float)AUDIO_SAMPLE_RATE;
constexpr float kInvFs                              = 1.0f / (float)AUDIO_SAMPLE_RATE;
constexpr float kInvN                               = 1.0f / (float)I2S_BLOCK_SIZE;
constexpr float kTwoPi                              = 6.283185307f;
constexpr float kPi                                 = 3.141592654f;

/* Small helpers -------------------------------------------------------------*/

ALWAYSINLINE float clampf(float x_, float lo_, float hi_) { return (x_ < lo_) ? lo_ : ((x_ > hi_) ? hi_ : x_); }
ALWAYSINLINE float maxf(float a_, float b_) { return (a_ > b_) ? a_ : b_; }
ALWAYSINLINE float minf(float a_, float b_) { return (a_ < b_) ? a_ : b_; }

// Phase in cycles, wrapped to 0..1
ALWAYSINLINE float wrap01(float ph_) { return ph_ - floorf(ph_); }

// Sine of a phase in cycles (0..1, any value is wrapped) from the 1024-point table, linear interpolation
ALWAYSINLINE float sin01(float ph_) {
    const float pos = wrap01(ph_) * (float)TRIG_TABLE_SIZE;
    const int32_t i = (int32_t)pos;
    const float f = pos - (float)i;
    const float a = sinTable[i & TRIG_TABLE_MASK];
    const float b = sinTable[(i + 1) & TRIG_TABLE_MASK];
    return a + (f * (b - a));
}

// tanh, rational approximation (exact at 0, +-1 above |x| 3)
ALWAYSINLINE float tanhFast(float x_) {
    if (x_ > 3.0f) return 1.0f;
    if (x_ < -3.0f) return -1.0f;
    const float x2 = x_ * x_;
    return x_ * (27.0f + x2) / (27.0f + (9.0f * x2));
}

// Saturation with unity peak: tanh(x g) / tanh(g); g = 1 is a bypass (the panels draw the same curve)
ALWAYSINLINE float driveShape(float x_, float gain_, float invNorm_) { return tanhFast(x_ * gain_) * invNorm_; }

// Triangle fold into -1..1 (wavefolder)
ALWAYSINLINE float foldUnit(float x_) {
    float y = (x_ + 1.0f) * 0.25f;
    y = (y - floorf(y)) * 4.0f;  // 0..4
    return (y < 2.0f) ? (y - 1.0f) : (3.0f - y);
}

/* ADAA: first-order antiderivative anti-aliasing, used where it pays (OVERDRIVE: -8 dB aliasing, synth FOLD: -6 dB)
   y[n] = (F(u[n]) - F(u[n-1])) / (u[n] - u[n-1]), F the antiderivative of the shaper: the shaper averaged over the sample
   interval, which suppresses much of the aliasing at audio rate. Cost: half a sample of delay and a (1 + z^-1) / 2
   treble roll-off in the near-linear region (-2.4 dB at 10 kHz), and a comb against a dry mix there. Filter DRIVE,
   DISTORTION and synth DRIVE keep the plain shapers: ADAA gained 0 .. 1.5 dB there for that cost and a logf / atanf
   per sample (DSP analysis 2026-11-26). Close inputs fall back to the shaper at the midpoint; every F is >= 0 near 0 so
   the float differences stay accurate. */
struct Adaa {
    float u1, F1;  // previous shaper input and its antiderivative
    void clear() { u1 = F1 = 0.0f; }
};

// antiderivative of foldUnit (periodic, 0 .. 0.5; without an offset, so small differences keep their precision)
ALWAYSINLINE float foldUnitF(float x_) {
    float y = (x_ + 1.0f) * 0.25f;
    y = (y - floorf(y)) * 4.0f;  // 0..4
    if (y < 2.0f) return 0.5f * (y - 1.0f) * (y - 1.0f);
    return 1.0f - (0.5f * (3.0f - y) * (3.0f - y));
}

ALWAYSINLINE float adaaFold(Adaa& s_, float u_) {
    const float F = foldUnitF(u_);
    const float du = u_ - s_.u1;
    const float y = (fabsf(du) > 1.0e-3f) ? ((F - s_.F1) / du) : foldUnit(0.5f * (u_ + s_.u1));
    s_.u1 = u_;
    s_.F1 = F;
    return y;
}

// main's OVERDRIVE curve (0026040, user 2026-11-27: "main sounded cleaner"): x - x^3 / 3, nearly linear for small x,
// then flat at 2/3 THRESHOLD. Main switched to the flat part at x = THRESHOLD, where the cubic is above it (a downward
// jump); here the flat part starts at the knee xk where the cubic reaches 2/3 THRESHOLD, so the curve is continuous.
// xk = 2 cos(acos(-t) / 3 - 2 pi / 3) for THRESHOLD t in 0 .. 1 (the root of x^3 - 3x + 2t = 0 in 0 .. 1).
ALWAYSINLINE float odKnee(float t_) { return 2.0f * cosf((acosf(-clampf(t_, 0.0f, 1.0f)) * 0.33333333f) - 2.0943951f); }
ALWAYSINLINE float odClip(float d_, float xk_, float c_) {
    if (d_ > xk_) return c_;
    if (d_ < -xk_) return -c_;
    return d_ - (d_ * d_ * d_ * 0.33333333f);
}
// 2^x for audio rates (exp2f is accurate and fast enough per block; never per sample)
ALWAYSINLINE float pow2(float x_) { return exp2f(x_); }

// Cosine of a phase in cycles, accurate near 0 (the table cosine is ~1e-5 off there, which moved low cutoffs:
// 20 Hz acted at 38 Hz): cos(w) = 1 - 2 sin^2(w / 2)
ALWAYSINLINE float cosAcc(float ph_) {
    const float h = sinFast(0.5f * ph_);
    return 1.0f - (2.0f * h * h);
}

// tan(pi f / fs), the bilinear prewarp of a cutoff in Hz
ALWAYSINLINE float tanPrewarp(float hz_) {
    const float a = 0.5f * hz_ * kInvFs;  // cycles
    return sinFast(a) / cosAcc(a);
}

enum BiquadType : uint8_t { BQ_LP = 0, BQ_HP, BQ_BP, BQ_BS, BQ_PEAK, BQ_LSHELF, BQ_HSHELF, BQ_AP };

/* TPT state-variable filter (Zavalishin / Simper): the bilinear transform of the same analog 2-pole as the RBJ biquads
   (same magnitude response, so the FILTER panel stays exact), but its states are integrator charges: the cutoff and Q
   can change every block (LFO, ENV) without the transients a biquad leaves, and it stays well behaved near Nyquist and at
   high resonance. Outputs: LP, HP, BP (0 dB peak, as BQ_BP) and notch (as BQ_BS). */
struct SvfCoef {
    float k, a1, a2, a3;
    uint8_t mode;  // BQ_LP / BQ_HP / BQ_BP / BQ_BS
};

struct SvfState {
    float ic1, ic2;
    void clear() { ic1 = ic2 = 0.0f; }
};

inline void svfDesign(SvfCoef& c_, uint8_t mode_, float hz_, float q_) {
    hz_ = clampf(hz_, 10.0f, 0.45f * kFs);
    if (q_ < 0.1f) q_ = 0.1f;
    const float g = tanPrewarp(hz_);
    c_.k = 1.0f / q_;
    c_.a1 = 1.0f / (1.0f + (g * (g + c_.k)));
    c_.a2 = g * c_.a1;
    c_.a3 = g * c_.a2;
    c_.mode = mode_;
}

ALWAYSINLINE float svfRun(const SvfCoef& c_, SvfState& s_, float x_) {
    const float v3 = x_ - s_.ic2;
    const float v1 = (c_.a1 * s_.ic1) + (c_.a2 * v3);
    const float v2 = s_.ic2 + (c_.a2 * s_.ic1) + (c_.a3 * v3);
    s_.ic1 = (2.0f * v1) - s_.ic1;
    s_.ic2 = (2.0f * v2) - s_.ic2;
    switch (c_.mode) {
        case BQ_LP: return v2;
        case BQ_HP: return x_ - (c_.k * v1) - v2;
        case BQ_BP: return c_.k * v1;
        default: return x_ - (c_.k * v1);  // BQ_BS
    }
}

// One-pole low-pass coefficient for a cutoff in Hz (y += c (x - y))
ALWAYSINLINE float onePoleCoef(float hz_) { return 1.0f - expf(-kTwoPi * hz_ * kInvFs); }

// Per-sample multiplier that decays by 60 dB in ms_ milliseconds
ALWAYSINLINE float decayMul(float ms_) { return (ms_ <= 0.0f) ? 0.0f : expf(-6.907755f / (ms_ * 0.001f * kFs)); }

// Block smoothing coefficient for a time constant in ms (one step per 32-sample block)
ALWAYSINLINE float blockCoef(float ms_) { return 1.0f - expf(-(float)kN / (ms_ * 0.001f * kFs)); }

/* White noise ---------------------------------------------------------------*/

struct Rng {
    uint32_t s;
    void seed(uint32_t s_) { s = (s_ == 0) ? 0x9E3779B9u : s_; }
    ALWAYSINLINE uint32_t nextU() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    ALWAYSINLINE float next() { return (float)(int32_t)nextU() * 4.656612873e-10f; }  // -1 .. 1
    ALWAYSINLINE float unit() { return (float)(nextU() >> 8) * 5.9604645e-8f; }         // 0 .. 1
};

/* Smoothed value: one-pole per block, linear ramp inside the block ----------*/

struct Smooth {
    float cur;   // value at the start of this block
    float next;  // value at the end of this block
    ALWAYSINLINE void reset(float v_) { cur = next = v_; }
    // advance one block towards target_ with coefficient a_ (0..1); returns the per-sample step
    ALWAYSINLINE float step(float target_, float a_) {
        cur = next;
        float n = cur + (a_ * (target_ - cur));
        if (fabsf(target_ - n) < 1.0e-5f) n = target_;
        next = n;
        return (next - cur) * kInvN;
    }
    ALWAYSINLINE bool zero() const { return (cur == 0.0f) && (next == 0.0f); }
};

/* Biquad (transposed direct form II) ----------------------------------------*/

struct BiquadCoef {
    float b0, b1, b2, a1, a2;
    void identity() {
        b0 = 1.0f;
        b1 = b2 = a1 = a2 = 0.0f;
    }
};

struct BiquadState {
    float z1, z2;
    void clear() { z1 = z2 = 0.0f; }
};

ALWAYSINLINE float biquad(const BiquadCoef& c_, BiquadState& s_, float x_) {
    const float y = (c_.b0 * x_) + s_.z1;
    s_.z1 = (c_.b1 * x_) - (c_.a1 * y) + s_.z2;
    s_.z2 = (c_.b2 * x_) - (c_.a2 * y);
    return y;
}

// Direct form I: the states are past inputs / outputs, so a coefficient change (a modulated cutoff) does not
// leave mismatched internal states behind (transposed form II clicks there). Used by FILTER 1 / 2.
struct BiquadDF1 {
    float x1, x2, y1, y2;
    void clear() { x1 = x2 = y1 = y2 = 0.0f; }
};

// 4-point, 3rd-order Hermite (Catmull-Rom) interpolation between x0 and x1 at t 0..1: much less high-frequency loss
// and imaging than linear for pitched / modulated reads, 4 reads and ~10 operations
ALWAYSINLINE float hermite4(float xm1_, float x0_, float x1_, float x2_, float t_) {
    const float c1 = 0.5f * (x1_ - xm1_);
    const float c2 = xm1_ - (2.5f * x0_) + (2.0f * x1_) - (0.5f * x2_);
    const float c3 = (0.5f * (x2_ - xm1_)) + (1.5f * (x0_ - x1_));
    return (((((c3 * t_) + c2) * t_) + c1) * t_) + x0_;
}

ALWAYSINLINE float biquadDf1(const BiquadCoef& c_, BiquadDF1& s_, float x_) {
    const float y = (c_.b0 * x_) + (c_.b1 * s_.x1) + (c_.b2 * s_.x2) - (c_.a1 * s_.y1) - (c_.a2 * s_.y2);
    s_.x2 = s_.x1;
    s_.x1 = x_;
    s_.y2 = s_.y1;
    s_.y1 = y;
    return y;
}


// RBJ cookbook designs (the same formulas as the panels, firmware sin / cos tables)
inline void biquadDesign(BiquadCoef& c_, uint8_t type_, float hz_, float q_, float gainDb_ = 0.0f) {
    hz_ = clampf(hz_, 10.0f, 0.45f * kFs);
    if (q_ < 0.1f) q_ = 0.1f;
    const float w = hz_ * kInvFs;  // cycles per sample
    const float cw = cosAcc(w);
    const float sw = sinFast(w);
    const float alpha = sw / (2.0f * q_);
    float b0, b1, b2, a0, a1, a2;
    switch (type_) {
        case BQ_LP:
            b0 = (1.0f - cw) * 0.5f;
            b1 = 1.0f - cw;
            b2 = b0;
            a0 = 1.0f + alpha;
            a1 = -2.0f * cw;
            a2 = 1.0f - alpha;
            break;
        case BQ_HP:
            b0 = (1.0f + cw) * 0.5f;
            b1 = -(1.0f + cw);
            b2 = b0;
            a0 = 1.0f + alpha;
            a1 = -2.0f * cw;
            a2 = 1.0f - alpha;
            break;
        case BQ_BP:
            b0 = alpha;
            b1 = 0.0f;
            b2 = -alpha;
            a0 = 1.0f + alpha;
            a1 = -2.0f * cw;
            a2 = 1.0f - alpha;
            break;
        case BQ_BS:
            b0 = 1.0f;
            b1 = -2.0f * cw;
            b2 = 1.0f;
            a0 = 1.0f + alpha;
            a1 = -2.0f * cw;
            a2 = 1.0f - alpha;
            break;
        case BQ_AP:
            b0 = 1.0f - alpha;
            b1 = -2.0f * cw;
            b2 = 1.0f + alpha;
            a0 = 1.0f + alpha;
            a1 = -2.0f * cw;
            a2 = 1.0f - alpha;
            break;
        case BQ_PEAK: {
            const float A = powf(10.0f, gainDb_ * 0.025f);
            b0 = 1.0f + (alpha * A);
            b1 = -2.0f * cw;
            b2 = 1.0f - (alpha * A);
            a0 = 1.0f + (alpha / A);
            a1 = -2.0f * cw;
            a2 = 1.0f - (alpha / A);
        } break;
        case BQ_LSHELF: {
            const float A = powf(10.0f, gainDb_ * 0.025f);
            const float beta = 2.0f * sqrtf(A) * alpha;
            b0 = A * ((A + 1.0f) - ((A - 1.0f) * cw) + beta);
            b1 = 2.0f * A * ((A - 1.0f) - ((A + 1.0f) * cw));
            b2 = A * ((A + 1.0f) - ((A - 1.0f) * cw) - beta);
            a0 = (A + 1.0f) + ((A - 1.0f) * cw) + beta;
            a1 = -2.0f * ((A - 1.0f) + ((A + 1.0f) * cw));
            a2 = (A + 1.0f) + ((A - 1.0f) * cw) - beta;
        } break;
        case BQ_HSHELF: {
            const float A = powf(10.0f, gainDb_ * 0.025f);
            const float beta = 2.0f * sqrtf(A) * alpha;
            b0 = A * ((A + 1.0f) + ((A - 1.0f) * cw) + beta);
            b1 = -2.0f * A * ((A - 1.0f) + ((A + 1.0f) * cw));
            b2 = A * ((A + 1.0f) + ((A - 1.0f) * cw) - beta);
            a0 = (A + 1.0f) - ((A - 1.0f) * cw) + beta;
            a1 = 2.0f * ((A - 1.0f) - ((A + 1.0f) * cw));
            a2 = (A + 1.0f) - ((A - 1.0f) * cw) - beta;
        } break;
        default:
            c_.identity();
            return;
    }
    const float inv = 1.0f / a0;
    c_.b0 = b0 * inv;
    c_.b1 = b1 * inv;
    c_.b2 = b2 * inv;
    c_.a1 = a1 * inv;
    c_.a2 = a2 * inv;
}

/* Band-limited steps for the oscillators ------------------------------------*/

// PolyBLEP correction for a discontinuity at phase 0 (t phase 0..1, dt phase increment)
ALWAYSINLINE float polyBlep(float t_, float dt_) {
    if (t_ < dt_) {
        const float x = t_ / dt_;
        return x + x - (x * x) - 1.0f;
    }
    if (t_ > 1.0f - dt_) {
        const float x = (t_ - 1.0f) / dt_;
        return (x * x) + x + x + 1.0f;
    }
    return 0.0f;
}

ALWAYSINLINE float sawBlep(float ph_, float dt_) { return ((2.0f * ph_) - 1.0f) - polyBlep(ph_, dt_); }

ALWAYSINLINE float squareBlep(float ph_, float dt_, float pw_) {
    float y = (ph_ < pw_) ? 1.0f : -1.0f;
    y += polyBlep(ph_, dt_);
    float t2 = ph_ - pw_;
    if (t2 < 0.0f) t2 += 1.0f;
    y -= polyBlep(t2, dt_);
    return y;
}

ALWAYSINLINE float triangle(float ph_) { return (ph_ < 0.5f) ? ((4.0f * ph_) - 1.0f) : (3.0f - (4.0f * ph_)); }

// Synth wave by index: 0 SAW, 1 SQUARE, 2 TRIANGLE, 3 SINE (kSynthWaveName)
ALWAYSINLINE float wave(uint8_t w_, float ph_, float dt_, float pw_) {
    switch (w_) {
        case 0: return sawBlep(ph_, dt_);
        case 1: return squareBlep(ph_, dt_, pw_);
        case 2: return triangle(ph_);
        default: return sin01(ph_);
    }
}

}  // namespace dsp

#endif
