// Audio path of the Controller: voices, parallel FILTER / EFFECT / REVERB routing, master EQ and output.
//
// Structure (UI_REDESIGN.md 5 "Audio structure", decisions of the DSP step 2026-11-26):
//
//   source -> FILTER 1 % / FILTER 2 % split -> dry / EFFECT 1 % / EFFECT 2 % / REVERB % -> sum -> MASTER EQ -> out
//
// - Sources: 10 layers (each a sample voice or a synth voice, Layer::source), the metronome and the line-in.
// - Every source is spread over 4 destinations (dry, EFF-1 in, EFF-2 in, REVERB in) and, inside each, over
//   4 filter splits with the weights (1-a)(1-b), a(1-b), (1-a)b, ab (a = FILTER 1 %, b = FILTER 2 %):
//   per destination FIL-1 runs at most twice and FIL-2 once, so every destination gets the filtered layer.
// - Decision (b): the dry level of a source is 1 - max(EFFECT 1 % x MIX 1, EFFECT 2 % x MIX 2); EFFECT % = 100
//   with MIX 100 is an insert, MIX 50 the old half dry / half wet. REVERB % sends the dry part (dry level x
//   REVERB %); the effect returns reach the reverb through their REVERB send (default 100), so by default the
//   reverb hears the mix that is heard. A module that is off takes no send and does not lower the dry level.
// - Returns: EFFECT MIX linear, its REV send into the reverb; REVERB MIX equal power (sin), as the panels.
// - Every parameter is read once per 32-sample block, smoothed (levels 5 ms, filter cutoff 10 ms) and ramped
//   inside the block: no clicks, no branches in the inner loops. State in DTCM, code in ITCM (Dsp.h).

#include "Controller.h"
#include "Dsp.h"

using namespace dsp;

////////////////////////////////////////////////////////////////////////////////
/* DSP State (DTCM) ----------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

namespace {

enum Dest : uint8_t { D_DRY = 0, D_E1 = 1, D_E2 = 2, D_REV = 3, D_COUNT = 4 };
enum Split : uint8_t { S_NONE = 0, S_F1 = 1, S_F2 = 2, S_F12 = 3, S_COUNT = 4 };

constexpr uint8_t kSrcMetro = kLayerLibrarySize;
constexpr uint8_t kSrcLineIn = kLayerLibrarySize + 1;
constexpr uint8_t kSources = kLayerLibrarySize + 2;

constexpr uint16_t kFilterTailBlocks = 96;  // at least ~70 ms of filter ringing after the last input
constexpr uint16_t kFilterStopped = 0xFFFF;  // FilterInst::idle: stopped, state cleared
// FILTER 1 / 2, EFFECT 1 / 2, REVERB and EQ ACTIVE on / off: an S-shaped fade of the module's sends and return
// (user decisions 2026-11-26: the 10 ms send smoothing alone switched too abruptly; 150 ms, then 250 ms)
constexpr float kModuleFadeMs = 250.0f;
// EFFECT TYPE change: the old type fades out in half of kModuleFadeMs, the new one in in the other half (S-curve;
// 2026-11-27, user decision "250 ms as ACTIVE"; was 10 ms each)
constexpr uint16_t kEffectFadeBlocks = (uint16_t)(((kModuleFadeMs * 0.5f) * 0.001f * 44100.0f / 32.0f) + 0.5f);  // 172
enum : uint8_t { MA_F1 = 0, MA_F2, MA_E1, MA_E2, MA_REV, MA_COUNT };
constexpr uint16_t kReverbQuietBlocks = 220; // > PREDELAY max: the reverb stops only when nothing can come out

/* FILTER 1 / 2 --------------------------------------------------------------*/

struct FilterInst {
    SvfState s1, s2;
    float lp;       // one-pole state (06 dB)
    SvfState o1, o2;  // the states of the old TYPE / SLOPE while it crossfades out (2026-11-27)
    float olp;
    uint16_t idle;  // blocks without input
};

// one TYPE / SLOPE structure: its coefficients and kind
struct FilterShape {
    SvfCoef c1, c2;  // TPT state-variable stages (12 dB each), the target of this block
    SvfCoef c1p, c2p;  // the set of the last block: coefficients ramp from it per sample (k scales BP at once)
    float opCoef;    // one-pole coefficient (06 dB LP / HP)
    bool onePole;
    bool opHigh;     // one-pole high-pass
    bool twoStage;   // 24 dB
};

struct FilterDsp {
    FilterShape sh;   // the current TYPE / SLOPE
    FilterShape old;  // the one before it, frozen, while the change crossfades
    bool xfOn;        // a TYPE / SLOPE change crossfades (kModuleFadeMs, S-curve): old and new run side by side
    float xf;         // crossfade progress 0 .. 1
    float xw0, xw1;   // S-curve weight of the new one at the start / end of this block
    float logHz;     // smoothed cutoff, log2 Hz
    float q;         // smoothed RESONANCE (Q)
    float follower;  // ENV: envelope of the filter input (0..1)
    Smooth mix;
    Smooth drv;      // DRIVE 0..100, 10 ms; gain / compensation / blend ramp inside the block
    float dG0, dG1, dI0, dI1, dM0, dM1;
    bool drive;
    uint8_t lastType, lastSlope, lastRes;
    uint8_t seenType, seenSlope;  // TYPE / SLOPE of the last block (a change waits one block to settle)
    float lastHz;
};

/* EFFECT 1 / 2 --------------------------------------------------------------*/

constexpr uint32_t kChorusLine = 8192;  // SDRAM chorus line (kChorusSize = 24000 available)
constexpr uint32_t kChorusMask = kChorusLine - 1;
constexpr uint16_t kFlangerLine = 512;
constexpr uint16_t kFlangerMask = kFlangerLine - 1;
constexpr uint32_t kDelayXfade = 882;   // 20 ms crossfade between two read heads on a DELAY TIME jump

/* 2x oversampling: polyphase IIR half-band (2026-11-27) ----------------------*/
// Two all-pass branches of first-order sections (hiir design, 8 coefficients, transition 0.04): images and aliases of
// the shaper more than 100 dB down, flat to 20 kHz, ~3 samples of delay. Used around the DISTORTION / OVERDRIVE
// shapers and the synth DRIVE (host: DISTORTION GAIN 24 dB on a 3 kHz sine, aliases -43 -> -82 dB).
constexpr uint8_t kOs2N = 8;
static const float kOs2C[kOs2N] = {0.040633461f, 0.150505129f, 0.300757056f, 0.460774505f,
                                   0.609524315f, 0.738503841f, 0.849223810f, 0.949742784f};
struct Os2 {
    float ux[kOs2N], uy[kOs2N];  // up-sampler sections
    float dx[kOs2N], dy[kOs2N];  // down-sampler sections
    void clear() { memset(this, 0, sizeof(*this)); }
};
ALWAYSINLINE void os2Stages(float& a_, float& b_, float* x_, float* y_) {
    for (uint8_t i = 0; i < kOs2N; i += 2) {
        const float t0 = ((a_ - y_[i]) * kOs2C[i]) + x_[i];
        x_[i] = a_;
        y_[i] = t0;
        a_ = t0;
        const float t1 = ((b_ - y_[i + 1]) * kOs2C[i + 1]) + x_[i + 1];
        x_[i + 1] = b_;
        y_[i + 1] = t1;
        b_ = t1;
    }
}
// one input sample -> two samples at 2 Fs (u0_ first)
ALWAYSINLINE void os2Up(Os2& o_, float in_, float& u0_, float& u1_) {
    u0_ = in_;
    u1_ = in_;
    os2Stages(u0_, u1_, o_.ux, o_.uy);
}
// two samples at 2 Fs (u0_ first) -> one output sample
ALWAYSINLINE float os2Down(Os2& o_, float u0_, float u1_) {
    float a = u1_;
    float b = u0_;
    os2Stages(a, b, o_.dx, o_.dy);
    return 0.5f * (a + b);
}

// Band-limited pitch-up read of the samples (2026-11-27): windowed sinc (Kaiser beta 8), 6 zero crossings, cut-off
// 0.95 / PITCH, so a sample read faster than 1:1 is low-passed under the new Nyquist instead of folding back. Host,
// below 15 kHz after the output low-pass: Hermite aliases up to 0 dB re a full-scale input sine at x2, this -70..-77 dB.
// 10 .. 26 taps (x1.01 .. x2); the table is half the kernel at kSincRes points per zero crossing, linearly interpolated.
constexpr int32_t kSincZ = 6;
constexpr int32_t kSincRes = 128;
constexpr int32_t kSincLen = kSincZ * kSincRes;
constexpr float kSincCut = 0.95f;

struct EffectDsp {
    uint8_t type;        // type the engine runs (follows Effect::type through a fade)
    float fade;          // type-change / reset fade 0..1
    bool wasActive;
    Smooth ret;          // return level (MIX)
    Smooth rev;          // REV send of the return
    uint16_t idle;       // blocks without input
    uint16_t silent;     // blocks with a silent output in a row
    bool running;        // false: no input for a while and the output is silent (an ON effect stops)
    float inRamp;        // line writes fade in over 5 ms after a reset (no step recorded mid-waveform)
    float fbPrev;        // feedback / input level of the last block (ramped, no zipper)
    float lvPrev;
    float toneLog;       // OVERDRIVE / DISTORTION TONE, smoothed in octaves

    // DELAY (line in SDRAM)
    uint32_t dW;
    uint32_t dFilled;    // samples written since the last reset: older line content reads as silence
    float dLagA, dLagB, dXf;
    float dLp;

    // CHORUS (line in SDRAM)
    uint32_t cW;
    uint32_t cFilled;
    float cPh[2];
    Smooth cLag;
    Smooth cDepth;

    // FLANGER
    uint16_t fW;
    float fPh;
    Smooth fLag;
    Smooth fWidth;
    bool lagFresh;   // CHORUS / FLANGER: TIME / DEPTH / WIDTH glides start at their targets after a reset
    float fLine[kFlangerLine];

    // PHASER
    float pPh;
    float pZ[4];
    float pLast;
    float pCoef;
    float pLo, pHi;      // START / END smoothed in octaves

    // COMPRESSOR / EXPANDER
    float gSmooth;
    float dynSlope;      // RATIO slope, smoothed 20 ms
    bool dynInit;

    // OVERDRIVE / DISTORTION
    float odHp;
    BiquadCoef toneC;
    BiquadDF1 toneS;     // DF1: TONE is redesigned while it moves (an LFO), TDF2 zippered there
    float odGain;        // GAIN of the last block (ramped inside the block; 0 = not set yet)

    float toneHz;

    // BITCRUSHER
    Os2 os;              // 2x oversampling of the DISTORTION / OVERDRIVE shaper
    float bPh;           // SAMPLERATE hold phase (0 .. 1, a new sample at 1)
    float bStep;         // RESOLUTION step of the last block (ramped; 0 = not set yet)
    float bHeld;
    float bLp;
    float bLim;          // THRESHOLD level of the last block (ramped; 0 = not set yet)
    float odThr;         // OVERDRIVE THRESHOLD / DISTORTION output scale of the last block (ramped; 0 = not set yet)
    float odDc;          // DISTORTION BIAS of the last block
    float dcX, dcY;      // DISTORTION DC blocker (~10 Hz): BIAS left a DC offset under a signal
};

/* REVERB ---------------------------------------------------------------------*/

constexpr uint16_t kCombSize[8] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
constexpr uint16_t kCombTotal = 1116 + 1188 + 1277 + 1356 + 1422 + 1491 + 1557 + 1617;
constexpr uint16_t kApSize[4] = {225, 556, 441, 341};
constexpr uint16_t kApTotal = 225 + 556 + 441 + 341;
constexpr uint16_t kApSizeR[4] = {248, 579, 464, 364};  // right channel: Freeverb stereo spread (+23) decorrelates it
constexpr uint16_t kApTotalR = 248 + 579 + 464 + 364;
// Right channel combs (2026-11-27, true stereo as the original Freeverb): its own 8 combs, the left lengths + 23
constexpr uint16_t kCombSizeR[8] = {1139, 1211, 1300, 1379, 1445, 1514, 1580, 1640};
constexpr uint16_t kCombTotalR = 1139 + 1211 + 1300 + 1379 + 1445 + 1514 + 1580 + 1640;
constexpr float kCombMeanLen = (float)kCombTotal / 8.0f;  // 1378 samples: RT60 of the old comb feedback
constexpr uint16_t kPreLine = 4608;   // PREDELAY up to 100 ms   (both lines in SDRAM, RAM_REVERB_ADDRESS: DTCM holds
constexpr uint16_t kSurLine = 1024;   // SURROUND up to 20 ms    the second comb set instead)
static_assert(((uint32_t)(kPreLine + kSurLine) * 4) <= kRevLineBytes, "reverb lines fit their SDRAM slot");
// Comb modulation: each comb length moves by up to 2 x kCombModDepth samples, slow sines in 8 phases (a little chorus in
// the tail takes the metallic ringing out of long DECAYs)
constexpr float kCombModDepth = 4.0f;
constexpr float kCombModHz = 0.31f;

struct ReverbDsp {
    float comb[kCombTotal];
    float combR[kCombTotalR];
    float ap[kApTotal];
    float apR[kApTotalR];
    float* pre;          // SDRAM (reverbClear sets them)
    float* sur;
    uint16_t cW[8], cWR[8];
    float cDamp[8], cDampR[8];
    float modPh;         // comb modulation phase 0..1
    float modOff[8];     // current modulation offset of each comb (samples)
    uint16_t aW[4];
    uint16_t aWR[4];
    Smooth width;        // SURROUND: 0 mono .. 1 the decorrelated right channel
    uint16_t preW, surW;
    Smooth scale;        // SIZE: comb length 0.6 .. 1.0
    Smooth surLag;
    Smooth ret;
    float fb[8], fbR[8];
    float damp1, damp2;  // DAMPING as the comb one-pole (damp1 glides, damp2 = 1 - damp1)
    uint8_t lastDecay, lastSize, lastDamp;
    float rt60;          // smoothed RT60 (s)
    BiquadCoef lowCut;
    BiquadState lowCutS;
    uint8_t lastLowCut;  // 0xFF: start state (DAMPING, LOW CUT, PREDELAY taken as they are)
    bool dampLfo, lowCutLfo;  // (kept for the start state)
    float lcLog;         // LOW CUT cutoff, log2 Hz, glides 20 ms
    Smooth lcMix;        // LOW CUT in / out (OFF <-> on), 10 ms
    float preA, preB;    // PREDELAY: the lag played and the next one; a change crossfades A -> B (no pitch slide)
    float preX;          // crossfade position 0..1 (1 = A only)
    uint16_t quiet;
    bool running;
    bool wasActive;
};

/* MASTER EQ ------------------------------------------------------------------*/

struct EqBand {
    BiquadCoef c;
    BiquadState s[2];
    float logHz, db, q;  // smoothed
    bool on;
    uint8_t lastF;       // frequency index of ltCache
    float ltCache;
};

struct EqDsp {
    EqBand band[6];
    Smooth wet;
    float wetT;          // ACTIVE fade position 0..1 (linear; wet = smoothstep, as the module ACTIVE fades)
    bool init;
};

/* SYNTH voices (one per layer, used while the layer is SYNTH) -----------------*/

constexpr uint16_t kPluckLine = 2048;
constexpr uint16_t kPluckMask = kPluckLine - 1;
static_assert(kPluckLine == kPluckLineSize, "PLUCK line length = its SDRAM slot (Global.h)");

enum EnvStage : uint8_t { ENV_OFF = 0, ENV_ATTACK, ENV_DECAY, ENV_RELEASE, ENV_HOLD };  // HOLD: a SLIDE note waits at full level

struct SynthVoice {
    bool active;
    bool melodic;
    uint8_t engine;
    float p[4];
    float level;         // note gain without LEVEL (fill / beat level, master, ACCENT)
    Smooth lvl;          // LEVEL x its LFO x level, 5 ms (continuous LFO)
    float jitter;        // JITTER draw of this note for the continuous LFOs
    float pAdd[4];       // ACCENT boost of A-D
    float hzOut;         // played frequency at the end of the last block (PITCH LFO included)

    // pitch (log2 Hz), glide per block
    float logHz, logTarget, baseLog;
    float glideK;      // per-block glide coefficient (0 = jump)
    float hz;

    // envelope (the panel model: linear attack, then e^(-4.6u) (1 - u^3) over DECAY)
    uint8_t stage;
    float env;
    float attInc;
    float attackSamples, decaySamples;
    float decExp, decMul, decU, decDu, decPeak;
    float relMul;
    uint32_t gateLeft;   // 0 = no gate
    bool slideOut;       // this note glides into the next one
    bool declick;        // fading out (~2 ms) before a waiting note starts
    bool holdOn;         // this note holds after its attack (SLIDE into the next beat)
    uint32_t holdLeft;   // HOLD timeout (0 = until the gate ends)
    uint32_t holdSamples;

    // arpeggio
    uint8_t arpCount, arpStep;
    int8_t arpSemis[8];
    uint32_t stepLen, stepLeft, stepGate;

    // engines
    float ph[8];
    float fbPrev;
    float sweep, sweepMul, sweepDepth;
    float click, clickMul;
    float burst, burstMul, tail;
    uint32_t t, nextBurst, gap;
    uint8_t burstsLeft;
    float n1, n2, nCoef, nHp;
    BiquadCoef nc;
    BiquadState ns;
    float detune;        // ANALOG osc 2 ratio
    float driveG, driveInv, driveMix;
    bool driveOs;          // this note runs its DRIVE 2x oversampled (decided at the note start: no path switch inside it)
    Os2 os;
    Adaa adFold;           // anti-aliased FOLD shaper
    float dcX, dcY;
    Rng rng;

    // PLUCK (Karplus-Strong): the line is in SDRAM (RAM_PLUCK_ADDRESS, one slot per layer; DTCM has no room for 10)
    float* line;
    uint16_t lw;
    float lPrev, lDamp, lLoss, lNoise, lNoiseMul;
};

/* Mixer state ---------------------------------------------------------------*/

struct SourceMix {
    Smooth w[D_COUNT][S_COUNT];
};

// g.modF index of the module LFO factors (filled once per block in processAudioBlock)
enum : uint8_t { MF_F1 = 0, MF_F2 = 4, MF_E1 = 8, MF_E2 = 12, MF_REV = 16, MF_F1X = 20, MF_F2X = 22, MF_E1X = 24, MF_E2X = 26, MF_REVX = 28, MF_COUNT = 30 };
// MF_F1X / MF_F2X: the optional FILTER LFOs on SLOPE (+0) and ENV (+1) (user decision 2026-11-26); MF_E1X / MF_E2X: EFFECT
// lfoC / lfoD; MF_REVX: REVERB PREDELAY (+0), SURROUND (+1) (user decision 2026-11-27)

struct AudioDsp {
    bool init;
    float src[kSources][kN];
    float bus[D_COUNT][S_COUNT][kN];
    bool used[D_COUNT][S_COUNT];
    bool wasLive[kSources];  // the source played in the last block (its sends jump to the live target on its first block)
    SourceMix mix[kSources];
    FilterDsp fil[2];
    FilterInst f1[D_COUNT][2];  // FIL-1: [dest][0] on the a(1-b) split, [1] on the ab split
    FilterInst f2[D_COUNT];
    EffectDsp fx[2];
    float fxOut[2][kN];
    ReverbDsp rev;
    float revL[kN], revR[kN];
    EqDsp eq;
    float outL[kN], outR[kN];
    float limGain;
    float limL[kN], limR[kN];  // LIMITER look-ahead: the block before the one coming in (0.7 ms latency)
    float limPk;               // peak of that block (the one played next)

    SynthVoice synth[kLayerLibrarySize];  // one voice per layer, used while the layer is a SYNTH layer
    Smooth layerLevel[kLayerLibrarySize];  // LEVEL x LFO of the sample layers (continuous)
    float lfoSm[kLfoLibrarySize];          // continuous LFO waves, smoothed 8 ms (no hard SQUARE / SAW / RANDOM edges)
    float modF[MF_COUNT];                  // module LFO factors (MF_...), smoothed 5 ms: assigning / switching glides
    float actT[MA_COUNT];                  // ACTIVE fade position 0..1 of FILTER 1 / 2, EFFECT 1 / 2, REVERB (linear; smoothstep applied)
    bool modInit;
    bool lfoSmInit[kLfoLibrarySize];
    float lfoJit[kLfoLibrarySize];         // module JITTER of each LFO (Lfo::cycleJitter), glided 60 ms
    float lineInDcX, lineInDcY, lineInLp1, lineInLp2, lineInEnv, lineInGate;
    float muteG;  // MUTE fade 0 .. 1 (audio_output; 0 at boot: the output fades in over 5 ms)
    bool muteHeld;  // muted and the faded look-ahead block played: the output is zero
    float liMuteG;  // LINE IN MUTE fade 0 .. 1
    float liVol;    // LINE IN x MASTER volume of the last block (ramped inside the block)
    uint32_t lineInHold;
    BiquadState lpfS[2];
    float sinc[kSincLen + 2];  // band-limited pitch-up kernel (audio_buildTables), half of it, 0 at the end
};

AudioDsp g DSP_DTCM;
volatile uint32_t dspRecoverCount = 0;  // times the non-finite safety net cleared the DSP (should stay 0; debugger)


/* Helpers ----------------------------------------------------------------------*/

// Effect MIX / REV of the type the engine runs (their LFO is added by the caller)
ALWAYSINLINE float effectMix(const Effect& e_, uint8_t type_) { return (float)e_.subEffect[type_].fData * 0.01f; }
// MIX law per type (user 2026-11-26: "the dry sound gets lost on DELAY", CHORUS / FLANGER unlike main): at the default
// MIX it gives main's DRY / WET. duck = how much of the sending layer's dry part goes (x its send), wet = the return.
//   DELAY: the echoes are added, the dry goes down to 0.5 at MIX 100 (0.75 at MIX 50; 2026-11-27)
//   CHORUS / FLANGER / PHASER: dry and wet together (main 75 / 75 at MIX 50; at MIX 100 dry 0.5, wet 1.5)
//   the others are inserts: dry 1 - MIX, wet MIX (main COMP / EXP 0 / 100 at MIX 100, OD / DIST / BITCRUSHER 25 / 75 at 75)
ALWAYSINLINE float effectDuck(uint8_t type_, float m_) {
    // DELAY: between the insert law (dry 1 - m, the dry got lost) and a send (dry 1, +3.7 dB at MIX 100 with LEVEL 100 /
    // FEEDBACK 60): the dry goes down to 0.5 (-6 dB) at MIX 100; loudness stays within -2 .. +1 dB at every MIX
    // (host measurement, drum loop, 2026-11-27, user decision "a ratio between the two")
    if (type_ == EF_DELAY) return 0.5f * m_;
    if ((type_ == EF_CHORUS) || (type_ == EF_FLANGER) || (type_ == EF_PHASER)) return 0.5f * m_;
    return m_;
}
ALWAYSINLINE float effectWet(uint8_t type_, float m_) {
    if ((type_ == EF_CHORUS) || (type_ == EF_FLANGER) || (type_ == EF_PHASER)) return 1.5f * m_;
    return m_;
}
// bipolar triangle -1..1 of a phase 0..1, starting at 0 and rising (main's CHORUS / FLANGER LFO), with rounded
// corners (2026-11-27, user decision): within kTriRound of a peak the line becomes a parabola of the same value and
// slope at the joint, so the pitch of the delayed voice turns over 2 x kTriRound of the cycle instead of jumping
// from +x to -x cents at once; scaled back to a peak of 1.
static constexpr float kTriRound = 0.05f;
ALWAYSINLINE float tri01(float ph_) {
    const float x = ph_ + 0.25f;
    const float f = x - (float)(int32_t)x;
    const bool top = (f >= 0.25f) && (f < 0.75f);        // around the +1 peak at f 0.5, else the -1 peak at f 0 / 1
    const float d = top ? fabsf(f - 0.5f) : ((f < 0.25f) ? f : (1.0f - f));  // phase distance to that peak
    const float y = (d < kTriRound) ? (1.0f - (2.0f * kTriRound) - ((2.0f / kTriRound) * d * d)) : (1.0f - (4.0f * d));
    return (top ? y : -y) * (1.0f / (1.0f - (2.0f * kTriRound)));
}
ALWAYSINLINE float sCurve(float t_) { return t_ * t_ * (3.0f - (2.0f * t_)); }  // smoothstep 0..1
ALWAYSINLINE float effectRev(const Effect& e_, uint8_t type_) { return (float)e_.subEffect[type_].eData * 0.01f; }

ALWAYSINLINE float pct(float v_) { return clampf(v_ * 0.01f, 0.0f, 1.0f); }

// x += in * (w0 + n dw), the ramped send of one source into one bus
DSP_ITCM void mixRamp(float* bus_, const float* in_, float w_, float dw_) {
    for (uint16_t n = 0; n < kN; n++) {
        bus_[n] += in_[n] * w_;
        w_ += dw_;
    }
}

/* FILTER ---------------------------------------------------------------------*/

// DRIVE: gain 1 .. 5 (+14 dB) into tanh, compensated to unity at -12 dBFS (the usual bus level); DRIVE 0 .. 10
// blends into the shaper so the first step is not a level jump
ALWAYSINLINE void filterDriveOf(float d_, float& g_, float& inv_, float& mix_) {
    g_ = 1.0f + (d_ * 0.04f);
    inv_ = 0.25f / tanhFast(0.25f * g_);
    mix_ = minf(d_ * 0.1f, 1.0f);
}

// Returns true when a new TYPE / SLOPE takes over in this block: the caller moves every instance's states to the old
// ones (filterSwapInst). The old structure keeps running, frozen, and the new one crossfades in over kModuleFadeMs
// (S-curve, 2026-11-27, user decision: as ACTIVE; it faded out to the dry sound and back in, ~100 ms of dry). A
// change during a crossfade waits for its end.
// sFreq_ / sRes_ / sDrive_: module LFO factors (1 = none). FREQUENCY moves on the log axis between 20 Hz and
// the set value, RESONANCE between Q 0.7 and the set Q, DRIVE between 0 and the set DRIVE (the set value is the top)
// sEnv_: the optional LFO on ENV (1 = none), between 0 and the set depth. sSlope_ is not used any more (2026-11-27:
// SLOPE takes no LFO, each slope step was a hard change); its factor slot stays 1.
DSP_ITCM bool filterUpdate(FilterDsp& f_, const Filter& p_, float inputPeak_, float sFreq_, float sRes_, float sDrive_, float sSlope_, float sEnv_) {
    bool swap = false;
    f_.sh.c1p = f_.sh.c1;  // no ramp unless the coefficients are redesigned below
    f_.sh.c2p = f_.sh.c2;
    // ENV: peak follower of the filter input, attack within a block, release ~150 ms
    const float pk = minf(inputPeak_, 1.0f);
    f_.follower = (pk > f_.follower) ? pk : (f_.follower * 0.9938f);

    // cutoff: FREQUENCY smoothed in octaves (10 ms), ENV shifts it by up to +-3 octaves
    // (a big jump is also slew-limited to 0.15 octave per block: the coefficients never leap)
    const float logMin = 4.3219281f;  // log2(20 Hz), the lowest FREQUENCY
    const float targetLog = logMin + (sFreq_ * (log2f((float)kFilterFrequencyDataLibrary[p_.frequency].data) - logMin));
    f_.logHz += clampf(blockCoef(10.0f) * (targetLog - f_.logHz), -0.15f, 0.15f);
    const float qMin = kFilterResonanceDataLibrary[kMinFilterResonance].data;
    const float qTarget = qMin + (sRes_ * (kFilterResonanceDataLibrary[p_.resonance].data - qMin));
    const bool qMoving = fabsf(qTarget - f_.q) > 1.0e-4f;
    if (qMoving) f_.q += blockCoef(15.0f) * (qTarget - f_.q);
    const float hz = clampf(pow2(f_.logHz + ((float)p_.env * sEnv_ * 0.03f * f_.follower)), 20.0f, 20000.0f);

    const uint8_t type = (p_.type >= FIL_LPF && p_.type <= FIL_BSF) ? p_.type : FIL_LPF;
    const uint8_t setSlope = (p_.slope <= 2) ? p_.slope : 1;
    (void)sSlope_;
    const uint8_t slope = setSlope;
    // crossfade of a change in progress
    const float xf0 = f_.xf;
    const bool xfWas = f_.xfOn;
    if (f_.xfOn) {
        f_.xf = minf(f_.xf + (((float)kN * kInvFs * 1000.0f) / kModuleFadeMs), 1.0f);
        if (f_.xf >= 1.0f) f_.xfOn = false;
    }
    // a change is taken once it has stood for one block: TYPE and SLOPE written one after the other (preset load)
    // land in one crossfade, not two
    const bool stable = (type == f_.seenType) && (slope == f_.seenSlope);
    f_.seenType = type;
    f_.seenSlope = slope;
    if (((type != f_.lastType) || (slope != f_.lastSlope)) && !f_.xfOn && (stable || (f_.lastType == 0xFF))) {
        if (f_.lastType != 0xFF) {
            f_.old = f_.sh;  // frozen: no coefficient ramp
            f_.old.c1p = f_.old.c1;
            f_.old.c2p = f_.old.c2;
            f_.xfOn = true;
            f_.xf = 0.0f;
        }
        f_.lastType = type;
        f_.lastSlope = slope;
        f_.lastHz = -1.0f;
        swap = true;
    }
    {
        // S-curve weights of the new structure, ramped inside the block (the last block of a crossfade ends at 1)
        const float a = (f_.xfOn || xfWas) ? (swap ? 0.0f : xf0) : 1.0f;
        const float b = (f_.xfOn || xfWas) ? f_.xf : 1.0f;
        f_.xw0 = a * a * (3.0f - (2.0f * a));
        f_.xw1 = b * b * (3.0f - (2.0f * b));
    }

    const uint8_t ty = f_.lastType;
    const uint8_t sl = f_.lastSlope;
    if (swap || qMoving || (fabsf(hz - f_.lastHz) > (0.0005f * hz))) {
        f_.lastHz = hz;
        const bool bw = (ty == FIL_BPF) || (ty == FIL_BSF);
        const float q = f_.q;
        static const uint8_t kBq[5] = {BQ_LP, BQ_LP, BQ_HP, BQ_BP, BQ_BS};
        f_.sh.onePole = (sl == 0) && !bw;
        f_.sh.opHigh = (ty == FIL_HPF);
        f_.sh.twoStage = (sl == 2);
        if (f_.sh.onePole) {
            const float g = tanPrewarp(hz);
            f_.sh.opCoef = g / (1.0f + g);  // bilinear (TPT) one-pole: matches the panel up to 20 kHz
        } else {
            const float qa = bw ? (maxf(0.5f, q * 0.5f) * ((sl == 0) ? 0.5f : 1.0f)) : q;
            svfDesign(f_.sh.c1, kBq[ty], hz, qa);
            if (f_.sh.twoStage) svfDesign(f_.sh.c2, kBq[ty], hz, bw ? maxf(0.5f, q * 0.5f) : 0.707f);
            if (swap) {  // a new TYPE / SLOPE starts from its own set (no ramp across structures)
                f_.sh.c1p = f_.sh.c1;
                f_.sh.c2p = f_.sh.c2;
            }
        }
    }

    // DRIVE smoothed (10 ms) and ramped inside the block
    (void)sDrive_;  // DRIVE takes no LFO since 2026-11-27 (it only moved the level)
    f_.drv.step((float)p_.drive, blockCoef(10.0f));
    filterDriveOf(f_.drv.cur, f_.dG0, f_.dI0, f_.dM0);
    filterDriveOf(f_.drv.next, f_.dG1, f_.dI1, f_.dM1);
    f_.drive = (f_.drv.cur > 0.0f) || (f_.drv.next > 0.0f);
    return swap;
}

// one structure on one sample (after DRIVE); t_: the place in the block for the coefficient ramp
ALWAYSINLINE float filterShapeRun(const FilterShape& h_, SvfState& s1_, SvfState& s2_, float& lp_, float d_, float t_) {
    if (h_.onePole) {
        const float v = (d_ - lp_) * h_.opCoef;
        const float lp = v + lp_;
        lp_ = lp + v;
        return h_.opHigh ? (d_ - lp) : lp;
    }
    SvfCoef c = h_.c1;
    c.k = h_.c1p.k + (t_ * (h_.c1.k - h_.c1p.k));
    c.a1 = h_.c1p.a1 + (t_ * (h_.c1.a1 - h_.c1p.a1));
    c.a2 = h_.c1p.a2 + (t_ * (h_.c1.a2 - h_.c1p.a2));
    c.a3 = h_.c1p.a3 + (t_ * (h_.c1.a3 - h_.c1p.a3));
    float y = svfRun(c, s1_, d_);
    if (h_.twoStage) {
        SvfCoef c2 = h_.c2;
        c2.k = h_.c2p.k + (t_ * (h_.c2.k - h_.c2p.k));
        c2.a1 = h_.c2p.a1 + (t_ * (h_.c2.a1 - h_.c2p.a1));
        c2.a2 = h_.c2p.a2 + (t_ * (h_.c2.a2 - h_.c2p.a2));
        c2.a3 = h_.c2p.a3 + (t_ * (h_.c2.a3 - h_.c2p.a3));
        y = svfRun(c2, s2_, y);
    }
    return y;
}

DSP_ITCM void filterRun(const FilterDsp& f_, FilterInst& s_, float* buf_, float mix_, float dMix_) {
    float g = f_.dG0, inv = f_.dI0, dm = f_.dM0;
    const float dg = (f_.dG1 - f_.dG0) * kInvN, di = (f_.dI1 - f_.dI0) * kInvN, ddm = (f_.dM1 - f_.dM0) * kInvN;
    float w = f_.xw0;
    const float dw = (f_.xw1 - f_.xw0) * kInvN;
    const bool xfade = f_.xfOn || (f_.xw0 < 1.0f);
    for (uint16_t n = 0; n < kN; n++) {
        const float x = buf_[n];
        float d = x;
        if (f_.drive) {
            d = x + (dm * (driveShape(x, g, inv) - x));
            g += dg;
            inv += di;
            dm += ddm;
        }
        const float t = (float)(n + 1) * kInvN;  // ramp from the last block's set to this block's
        float y = filterShapeRun(f_.sh, s_.s1, s_.s2, s_.lp, d, t);
        if (xfade) {
            // TYPE / SLOPE crossfade: the old structure on its own states, the new one weighted in (S-curve)
            const float yo = filterShapeRun(f_.old, s_.o1, s_.o2, s_.olp, d, t);
            w += dw;
            y = yo + (w * (y - yo));
        }
        buf_[n] = x + (mix_ * (y - x));  // MIX: (1 - MIX) dry + MIX filtered
        mix_ += dMix_;
    }
    if (!xfade) {
        // no crossfade (any more): the old states go, or they would stay frozen and keep the instance from ever
        // stopping (filterActive adds them up)
        s_.o1.clear();
        s_.o2.clear();
        s_.olp = 0.0f;
    }
}

// a new TYPE / SLOPE: the running states go to the old structure, the new one starts from rest
ALWAYSINLINE void filterSwapInst(FilterInst& s_) {
    s_.o1 = s_.s1;
    s_.o2 = s_.s2;
    s_.olp = s_.lp;
    s_.s1.clear();
    s_.s2.clear();
    s_.lp = 0.0f;
}

ALWAYSINLINE void filterClear(FilterInst& s_) {
    s_.s1.clear();
    s_.s2.clear();
    s_.lp = 0.0f;
    s_.o1.clear();
    s_.o2.clear();
    s_.olp = 0.0f;
}

// Should this instance run this block? It stops (state cleared) only after kFilterTailBlocks without
// input AND once its state has decayed: a resonant low cutoff keeps ringing longer than the block count.
ALWAYSINLINE bool filterActive(FilterInst& s_, bool input_) {
    if (input_) {
        s_.idle = 0;
        return true;
    }
    if (s_.idle == kFilterStopped) return false;
    if (s_.idle < kFilterTailBlocks) s_.idle++;
    const float st = fabsf(s_.s1.ic1) + fabsf(s_.s1.ic2) + fabsf(s_.s2.ic1) + fabsf(s_.s2.ic2) + fabsf(s_.lp) + fabsf(s_.o1.ic1) + fabsf(s_.o1.ic2) +
                     fabsf(s_.o2.ic1) + fabsf(s_.o2.ic2) + fabsf(s_.olp);
    if ((s_.idle >= kFilterTailBlocks) && (st < 1.0e-6f)) {
        filterClear(s_);
        s_.idle = kFilterStopped;
        return false;
    }
    return true;
}

/* EFFECT ---------------------------------------------------------------------*/

void effectReset(EffectDsp& e_, bool ramp_ = true) {
    e_.inRamp = ramp_ ? 0.0f : 1.0f;
    e_.lagFresh = true;
    e_.fbPrev = 0.0f;
    e_.lvPrev = -1.0f;  // DELAY: seed LEVEL / FEEDBACK at their targets on the first run (they ramped up from 0: the
                        // first hit after a silence went into the line attenuated, 2026-11-27)
    e_.toneLog = -1.0f;
    e_.odGain = 0.0f;
    e_.odThr = 0.0f;
    e_.odDc = 0.0f;
    e_.dcX = 0.0f;
    e_.dcY = 0.0f;
    e_.bLim = 0.0f;
    e_.dFilled = 0;
    e_.dLp = 0.0f;
    e_.dXf = 1.0f;
    e_.cFilled = 0;
    memset(e_.fLine, 0, sizeof(e_.fLine));
    if (ramp_) {
        // LFO phases start over only on (re)activation / TYPE change. The idle stop keeps them (and
        // effectIdleTick runs them on), so the sweep keeps rising and falling across sparse hits, as main.
        e_.cPh[0] = 0.0f;
        e_.cPh[1] = 0.125f;  // voice 2 half way up its triangle (main: shiftMax / 2)
        e_.fPh = 0.0f;
        e_.pPh = 0.0f;
    }
    e_.pZ[0] = e_.pZ[1] = e_.pZ[2] = e_.pZ[3] = 0.0f;
    e_.pLast = 0.0f;
    e_.pLo = e_.pHi = 0.0f;
    e_.gSmooth = 0.0f;
    e_.dynInit = false;
    e_.odHp = 0.0f;
    e_.toneS.clear();
    e_.toneHz = -1.0f;
    e_.os.clear();
    e_.bPh = 0.0f;
    e_.bStep = 0.0f;
    e_.bHeld = 0.0f;
    e_.bLp = 0.0f;
}

// Hermite-interpolated read of a delay line (power-of-two length), lag_ >= 3 samples: the 4 points (lag + 1 .. lag - 2)
// are all written ones (w_ is the slot written next)
ALWAYSINLINE float lineRead(const volatile float* line_, uint32_t mask_, uint32_t w_, float lag_) {
    const float pos = (float)w_ - lag_;
    const int32_t i = (int32_t)floorf(pos);
    const float fr = pos - (float)i;
    return hermite4(line_[(uint32_t)(i - 1) & mask_], line_[(uint32_t)i & mask_], line_[(uint32_t)(i + 1) & mask_],
                    line_[(uint32_t)(i + 2) & mask_], fr);
}

// sA_ / sB_: module LFO factors of the two main values of the type, sC_ / sD_ of the two other ones (kEffectOrder,
// 1 = none; user decision 2026-11-27: every EFFECT value but ACTIVE / TYPE takes an LFO). The set value is the top.
DSP_ITCM void effectRun(EffectDsp& e_, Effect& p_, uint8_t num_, const float* in_, float* out_, float tempo_, float sA_, float sB_, float sC_, float sD_) {
    switch (e_.type) {
        case EF_DELAY: {
            // TIME in beats of the real tempo; a jump crossfades two read heads (20 ms)
            Delay& d = p_.delay;
            volatile float* line = (volatile float*)p_.delayAddress;
            const float beat = (60.0f * kFs) / maxf(tempo_, 20.0f);
            // TIME takes no LFO (2026-11-27: note-value steps); sC_ is not used for DELAY
            const float lagT = clampf(beat * d.time, 1.0f, (float)(kDelaySize - 2));
            // a fresh line (boot, reset): both heads start at the target (a crossfade from the boot lag of 1 sample
            // played the hit back at once and fed it into a 1-sample loop; 2026-11-27)
            if (e_.dFilled == 0) {
                e_.dLagA = e_.dLagB = lagT;
                e_.dXf = 1.0f;
            }
            // a new TIME crossfades the heads; changes under 0.3 % (tempo jitter of an external clock, 0.1 BPM steps)
            // are let pass, so the heads do not crossfade every few pulses (2026-11-27)
            if ((e_.dXf >= 1.0f) && (fabsf(lagT - e_.dLagA) >= maxf(1.0f, 0.003f * lagT))) {
                e_.dLagB = lagT;
                e_.dXf = 0.0f;
            }
            if (e_.lvPrev < 0.0f) {
                e_.lvPrev = d.level * sB_;
                e_.fbPrev = d.feedback * sA_;
            }
            float level = e_.lvPrev;
            float fb = e_.fbPrev;
            const float lvT = level + (blockCoef(10.0f) * ((d.level * sB_) - level));
            const float fbT = fb + (blockCoef(10.0f) * ((d.feedback * sA_) - fb));
            const float dLevel = (lvT - level) * kInvN;
            const float dFb = (fbT - fb) * kInvN;
            e_.lvPrev = lvT;
            e_.fbPrev = fbT;
            float damp = d.dampingAlpha;
            if (sD_ < 1.0f) {  // DAMPING LFO: 0 .. set (the same curve as Delay::update)
                const float ff = (101.0f - ((float)d.dDamping * sD_)) * 0.01f;
                damp = ff * ff;
            }
            damp = minf(damp, 1.0f);  // DAMPING 0 gave 1.0201: +4 % at Nyquist on every repeat
            for (uint16_t n = 0; n < kN; n++) {
                uint32_t rA = (e_.dW + kDelaySize - (uint32_t)e_.dLagA) % kDelaySize;
                float yA = ((uint32_t)e_.dLagA <= e_.dFilled) ? line[rA] : 0.0f;
                float y = yA;
                if (e_.dXf < 1.0f) {
                    uint32_t rB = (e_.dW + kDelaySize - (uint32_t)e_.dLagB) % kDelaySize;
                    const float yB = ((uint32_t)e_.dLagB <= e_.dFilled) ? line[rB] : 0.0f;
                    y = yA + (e_.dXf * (yB - yA));
                    e_.dXf += 1.0f / (float)kDelayXfade;
                    if (e_.dXf >= 1.0f) {
                        e_.dXf = 1.0f;
                        e_.dLagA = e_.dLagB;
                    }
                }
                // damping: one-pole low-pass in the feedback loop
                e_.dLp += damp * (((in_[n] * level * e_.inRamp) + (y * fb)) - e_.dLp);
                line[e_.dW] = e_.dLp;
                e_.inRamp = minf(e_.inRamp + (1.0f / 220.0f), 1.0f);
                level += dLevel;
                fb += dFb;
                if (++e_.dW >= kDelaySize) e_.dW = 0;
                if (e_.dFilled < kDelaySize) e_.dFilled++;
                out_[n] = y;
            }
        } break;

        case EF_CHORUS: {
            // two voices as main: time, depth and rate x 1 / 0.75, triangle LFOs (voice 2 starts half way up), interpolated reads
            Chorus& c = p_.chorus;
            volatile float* line = (volatile float*)p_.chorusAddress;
            const float tLo = kChorusTimeDataLibrary[0].data;
            const float lagT = (tLo + (sC_ * (c.time - tLo))) * kFs;  // TIME LFO: the shortest time .. set
            if (e_.lagFresh) {  // after a reset the TIME / DEPTH glides start at their targets (no pitch swoop on start)
                e_.cLag.reset(lagT);
                e_.cDepth.reset(c.depth * sA_);
                e_.lagFresh = false;
            }
            const float dLag = e_.cLag.step(lagT, blockCoef(80.0f));  // a TIME jump glides (pitch swoop, no step)
            const float dDep = e_.cDepth.step(c.depth * sA_, blockCoef(30.0f));
            float lag = e_.cLag.cur;
            float dep = e_.cDepth.cur;
            const float rLo = kChorusRateDataLibrary[0].data;  // RATE LFO bottom: the slowest rate, not 0 (a frozen sweep rings)
            const float inc0 = (rLo + (sB_ * (c.rate - rLo))) * kInvFs;
            const float inc1 = inc0 * 0.75f;
            float fb = e_.fbPrev;
            const float fbT = fb + (blockCoef(10.0f) * ((c.feedback * sD_) - fb));
            const float dFb = (fbT - fb) * kInvN;
            e_.fbPrev = fbT;
            for (uint16_t n = 0; n < kN; n++) {
                float acc = 0.0f;
                for (uint8_t v = 0; v < 2; v++) {
                    const float vc = (v == 0) ? 1.0f : 0.75f;
                    const float vl = lag * vc;
                    const float amp = maxf((dep * vc * vl) - 2.0f, 0.0f);
                    const float l = clampf(vl - (amp * tri01(e_.cPh[v])) + 2.0f, 3.0f, (float)(kChorusLine - 4));  // rising LFO = shorter delay (main)
                    acc += (((uint32_t)l + 2u) < e_.cFilled) ? lineRead(line, kChorusMask, e_.cW, l) : 0.0f;
                }
                acc *= 0.5f;
                e_.cPh[0] = wrap01(e_.cPh[0] + inc0);
                e_.cPh[1] = wrap01(e_.cPh[1] + inc1);
                line[e_.cW] = (in_[n] * e_.inRamp) + (acc * fb);
                e_.inRamp = minf(e_.inRamp + (1.0f / 220.0f), 1.0f);
                fb += dFb;
                e_.cW = (e_.cW + 1) & kChorusMask;
                if (e_.cFilled < kChorusLine) e_.cFilled++;
                out_[n] = acc;
                lag += dLag;
                dep += dDep;
            }
        } break;

        case EF_FLANGER: {
            // short delay swept by WIDTH between TIME and TIME x (1 + WIDTH), triangle LFO from TIME up (main)
            Flanger& f = p_.flanger;
            const float ftLo = kFlangerTimeDataLibrary[0].data;
            if (e_.lagFresh) {
                e_.fLag.reset((ftLo + (sC_ * (f.time - ftLo))) * kFs);
                e_.fWidth.reset(f.width * sA_);
                e_.lagFresh = false;
            }
            const float dLag = e_.fLag.step((ftLo + (sC_ * (f.time - ftLo))) * kFs, blockCoef(30.0f));  // TIME LFO
            const float dWid = e_.fWidth.step(f.width * sA_, blockCoef(30.0f));
            float lag = e_.fLag.cur;
            float wid = e_.fWidth.cur;
            const float rLo = kFlangerRateDataLibrary[0].data;
            const float inc = (rLo + (sB_ * (f.rate - rLo))) * kInvFs;
            float fb = e_.fbPrev;
            const float fbT = fb + (blockCoef(10.0f) * ((f.feedback * sD_) - fb));
            const float dFb = (fbT - fb) * kInvN;
            e_.fbPrev = fbT;
            for (uint16_t n = 0; n < kN; n++) {
                const float mod = 0.5f + (0.5f * tri01(e_.fPh - 0.25f));  // 0 at phase 0, 1 half way
                const float l = clampf(lag * (1.0f + (wid * mod)), 3.0f, (float)(kFlangerLine - 4));
                const float y = lineRead(e_.fLine, kFlangerMask, e_.fW, l);
                e_.fLine[e_.fW] = (in_[n] * e_.inRamp) + (y * fb);
                e_.inRamp = minf(e_.inRamp + (1.0f / 220.0f), 1.0f);
                fb += dFb;
                e_.fW = (e_.fW + 1) & kFlangerMask;
                e_.fPh = wrap01(e_.fPh + inc);
                out_[n] = y;
                lag += dLag;
                wid += dWid;
            }
        } break;

        case EF_PHASER: {
            // 4 first-order all-pass stages swept between START and END (log), coefficient per block
            Phaser& ph = p_.phaser;
            const float loSet = log2f(maxf((float)ph.startFreq, 20.0f));
            const float loT = 4.3219281f + (sC_ * (loSet - 4.3219281f));  // START LFO: 20 Hz .. set (log)
            const float hiSet = log2f(maxf((float)ph.endFreq, (float)ph.startFreq));
            const float hiT = loT + (sD_ * maxf(hiSet - loT, 0.0f));      // END LFO: START .. set (log)
            if (e_.pLo <= 0.0f) {
                e_.pLo = loT;
                e_.pHi = hiT;
            }
            e_.pLo += blockCoef(20.0f) * (loT - e_.pLo);
            e_.pHi += blockCoef(20.0f) * (hiT - e_.pHi);
            const float rLo = kPhaserRateDataLibrary[0].data;
            e_.pPh = wrap01(e_.pPh + ((rLo + (sB_ * (ph.rate - rLo))) * (float)kN * kInvFs));
            const float m = 0.5f + (0.5f * sin01(e_.pPh));
            const float fc = pow2(e_.pLo + (m * maxf(e_.pHi - e_.pLo, 0.0f)));
            const float tw = sinFast(0.5f * fc * kInvFs) / cosFast(0.5f * fc * kInvFs);  // tan(pi fc / fs)
            const float target = (tw - 1.0f) / (tw + 1.0f);
            const float dCoef = (target - e_.pCoef) * kInvN;
            float a = e_.pCoef;
            float fb = e_.fbPrev;
            const float fbT = fb + (blockCoef(10.0f) * ((ph.feedback * sA_) - fb));
            const float dFb = (fbT - fb) * kInvN;
            e_.fbPrev = fbT;
            for (uint16_t n = 0; n < kN; n++) {
                float x = in_[n] + (e_.pLast * fb);
                fb += dFb;
                for (uint8_t k = 0; k < 4; k++) {
                    const float y = (a * x) + e_.pZ[k];
                    e_.pZ[k] = x - (a * y);
                    x = y;
                }
                e_.pLast = x;
                out_[n] = x;
                a += dCoef;
            }
            e_.pCoef = target;
        } break;

        case EF_COMPRESSOR:
        case EF_EXPANDER: {
            // gain computer in dB with attack / release ballistics (the old engines, per block parameters)
            const bool comp = (e_.type == EF_COMPRESSOR);
            // THRESHOLD (main value): between the lowest threshold (-24 dB) and the set one
            const float thrLo = comp ? kCompressorThresholdDataLibrary[0].data : kExpanderThresholdDataLibrary[0].data;
            const float thr = thrLo + (sA_ * ((comp ? p_.compressor.threshold : p_.expander.threshold) - thrLo));
            // RATIO between 1 (no gain change) and the set ratio
            // (COMPRESSOR RATIO takes no LFO since 2026-11-27: barely audible; EXPANDER RATIO does)
            const float ratio = 1.0f + ((comp ? 1.0f : sB_) * ((comp ? p_.compressor.rate : p_.expander.rate) - 1.0f));
            const float att = comp ? p_.compressor.attackAlpha : p_.expander.attackAlpha;
            const float rel = comp ? p_.compressor.releaseAlpha : p_.expander.releaseAlpha;
            // ATTACK / RELEASE take no LFO (2026-11-27, user decision: barely audible); sC_ / sD_ unused here
            // RATIO slope smoothed (20 ms): a ratio jump would step the gain computer
            const float slopeT = comp ? ((1.0f / maxf(ratio, 1.0f)) - 1.0f) : (ratio - 1.0f);
            if (!e_.dynInit) {
                e_.dynSlope = slopeT;
                e_.dynInit = true;
            }
            e_.dynSlope += blockCoef(20.0f) * (slopeT - e_.dynSlope);
            const float slope = e_.dynSlope;
            float gs = e_.gSmooth;
            for (uint16_t n = 0; n < kN; n++) {
                const float x = in_[n];
                const float db = fast_lin2db(maxf(fabsf(x), 1.0e-7f));
                float gr = 0.0f;
                if (comp ? (db > thr) : (db < thr)) gr = maxf((db - thr) * slope, -80.0f);  // at most -80 dB (silence gave -4000 dB)
                const float a = comp ? ((gr < gs) ? att : rel) : ((gr > gs) ? att : rel);
                gs = ((1.0f - a) * gr) + (a * gs);
                out_[n] = x * fast_db2lin(gs);
            }
            e_.gSmooth = gs;
        } break;

        case EF_OVERDRIVE: {
            // COLOR pre high-pass, main's cubic curve flat from its knee at 2/3 THRESHOLD (odClip), TONE low-pass. No ADAA
            // (2026-11-27): main had none, and with it the drive sounded darker and less clean than main (host A/B:
            // correlation with main 0.91 -> 0.99, every band within 1 dB without it)
            Overdrive& o = p_.overdrive;
            {
                // TONE smoothed in octaves (10 ms), the low-pass redesigned while it moves
                const float tl = 4.3219281f + (sB_ * (log2f(maxf((float)o.tone, 20.0f)) - 4.3219281f));  // TONE: 20 Hz .. set
                const bool first = (e_.toneLog < 0.0f);
                if (first || (fabsf(tl - e_.toneLog) > 1.0e-4f)) {
                    e_.toneLog = first ? tl : (e_.toneLog + (blockCoef(30.0f) * (tl - e_.toneLog)));
                    biquadDesign(e_.toneC, BQ_LP, pow2(e_.toneLog), 0.707f);
                }
            }
            // GAIN in dB between 0 and the set gain, ramped inside the block (no zipper under an LFO)
            const float gT = (sA_ < 1.0f) ? powf(o.gain, sA_) : o.gain;
            float gain = (e_.odGain > 0.0f) ? e_.odGain : gT;
            const float dGain = (gT - gain) * kInvN;
            e_.odGain = gT;
            // THRESHOLD ramped too (flat level 2/3 THRESHOLD and the knee, a knob step clicked otherwise)
            // THRESHOLD LFO: the lowest threshold .. set (in dB)
            const float odThrLo = kOverdriveThresholdDataLibrary[0].data;
            const float tT = clampf((sC_ < 1.0f) ? powf(10.0f, (odThrLo + (sC_ * (o.thresholddB - odThrLo))) * 0.05f) : o.threshold, 1.0e-4f, 1.0f);
            float thr = (e_.odThr > 0.0f) ? e_.odThr : tT;
            float xk = odKnee(thr);
            const float dThr = (tT - thr) * kInvN;
            const float dXk = (odKnee(tT) - xk) * kInvN;
            e_.odThr = tT;
            const float alpha = (sD_ < 1.0f) ? maxf(1.0f - ((float)o.dDriveColor * 0.008f * sD_), 0.1f) : o.preFilterAlpha;  // COLOR LFO
            for (uint16_t n = 0; n < kN; n++) {
                const float x = in_[n];
                const float hp = x - e_.odHp;
                e_.odHp = (x * alpha) + (e_.odHp * (1.0f - alpha));
                // the curve runs at 2 Fs (2026-11-27): its harmonics above Nyquist no longer fold back
                float u0, u1;
                os2Up(e_.os, hp, u0, u1);
                const float flat = 0.6666667f * thr;
                const float s = os2Down(e_.os, odClip(u0 * gain, xk, flat), odClip(u1 * gain, xk, flat));
                out_[n] = biquadDf1(e_.toneC, e_.toneS, s);
                gain += dGain;
                thr += dThr;
                xk += dXk;
            }
        } break;

        case EF_DISTORTION: {
            // asymmetric arctan clipper (BIAS), TONE low-pass
            Distortion& d = p_.distortion;
            {
                const float tl = 4.3219281f + (sB_ * (log2f(maxf((float)d.tone, 20.0f)) - 4.3219281f));  // TONE: 20 Hz .. set
                const bool first = (e_.toneLog < 0.0f);
                if (first || (fabsf(tl - e_.toneLog) > 1.0e-4f)) {
                    e_.toneLog = first ? tl : (e_.toneLog + (blockCoef(30.0f) * (tl - e_.toneLog)));
                    biquadDesign(e_.toneC, BQ_LP, pow2(e_.toneLog), 0.707f);
                }
            }
            const float gT = (sA_ < 1.0f) ? powf(d.gain, sA_) : d.gain;  // GAIN in dB between 0 and the set gain, ramped
            float gain = (e_.odGain > 0.0f) ? e_.odGain : gT;
            const float dGain = (gT - gain) * kInvN;
            e_.odGain = gT;
            // THRESHOLD (output scale) and BIAS ramped inside the block: a knob step clicked
            const float bias = d.bias * sD_;  // BIAS LFO: 0 .. set
            const float dThrLo = kDistortionThresholdDataLibrary[0].data;
            const float kT = 0.63661977f * ((sC_ < 1.0f) ? powf(10.0f, (dThrLo + (sC_ * (d.thresholddB - dThrLo))) * 0.05f) : d.threshold);  // 2 / pi; THRESHOLD LFO
            const bool init = (e_.odThr <= 0.0f);
            float k = init ? kT : e_.odThr;
            float bs = init ? bias : e_.odDc;
            const float dK = (kT - k) * kInvN;
            const float dB = (bias - bs) * kInvN;
            e_.odThr = maxf(kT, 1.0e-6f);
            e_.odDc = bias;
            for (uint16_t n = 0; n < kN; n++) {
                // BIAS shifts the curve; atan(bias) is removed so silence stays at 0 (no DC). At 2 Fs (2026-11-27).
                float u0, u1;
                os2Up(e_.os, in_[n], u0, u1);
                const float ab = atanFast(bs);
                const float s0 = k * os2Down(e_.os, atanFast((u0 * gain) + bs) - ab, atanFast((u1 * gain) + bs) - ab);
                // removing atan(bias) zeroes silence only: with a signal BIAS shifts the mean (up to ~-10 dBFS DC that
                // stepped with every hit, 2026-11-27 review). One-pole DC blocker, ~10 Hz.
                const float s = s0 - e_.dcX + (0.99857f * e_.dcY);
                e_.dcX = s0;
                e_.dcY = s;
                out_[n] = biquadDf1(e_.toneC, e_.toneS, s);
                gain += dGain;
                k += dK;
                bs += dB;
            }
        } break;

        case EF_BITCRUSHER: {
            // sample and hold (SAMPLERATE), fold / clip at THRESHOLD, bit mask (RESOLUTION), SMOOTH low-pass
            Bitcrusher& b = p_.bitcrusher;
            // SAMPLERATE: a new sample every N inputs (N = the divider). Its LFO moves N continuously between 1 and the
            // set divider (2026-11-27, user: "LFO on RESOLUTION and SAMPLERATE"; whole steps jumped by up to 25 dB in
            // the spectrum): a fractional N alternates holds of floor / ceil length through a phase. A whole N (no
            // LFO) restarts the phase at 0 on each sample: exactly N inputs per hold, as before.
            const float nSet = (float)((b.sampleCounterMax > 0) ? b.sampleCounterMax : 1);
            const float nHold = (sC_ < 0.9999f) ? (1.0f + (maxf(sC_, 0.0f) * (nSet - 1.0f))) : nSet;
            const float phInc = 1.0f / nHold;
            const bool nWhole = fabsf(nHold - roundf(nHold)) < 1.0e-3f;
            // THRESHOLD (fold / clip level) between -24 dB and the set threshold, ramped inside the block
            const float limT = (sB_ < 1.0f) ? powf(10.0f, (-24.0f + (sB_ * ((float)b.threshold + 24.0f))) * 0.05f) : b.limitPos;
            float lp = (e_.bLim > 0.0f) ? e_.bLim : limT;
            const float dLim = (limT - lp) * kInvN;
            e_.bLim = limT;
            // RESOLUTION: 2^bits levels over -1..+1, mid-rise (levels at +-step / 2, +-3 step / 2 ...; no level at 0).
            // Rounding to the nearest level of a grid with a 0 level left a dead zone of +-step / 2: at 2 bits every
            // signal below -12 dBFS became 0 (silence). Mid-rise keeps main's sound (main truncated, a 0 / -step square
            // on small signals) without its DC. Its LFO moves the bit depth continuously between 2 bits and the set
            // depth (fractional bits: step 2^(1 - bits)), ramped inside the block; whole bits jumped the noise floor
            // by 6 dB per step (2026-11-27).
            const int32_t bits = (b.resolution < 1) ? 1 : ((b.resolution > 24) ? 24 : (int32_t)b.resolution);
            const float bitsLo = (bits > 2) ? 2.0f : (float)bits;
            const float stepT = (sA_ < 0.9999f) ? exp2f(1.0f - (bitsLo + (maxf(sA_, 0.0f) * ((float)bits - bitsLo)))) : ldexpf(1.0f, 1 - bits);
            float step = (e_.bStep > 0.0f) ? e_.bStep : stepT;
            const float dStep = (stepT - step) * kInvN;
            e_.bStep = stepT;
            const bool fold = (b.mode == BIT_FOLD);
            float sm = minf(b.smoothAlpha, 1.0f);  // SMOOTH 0 gave 1.02: a small alternating overshoot
            if (sD_ < 1.0f) {  // SMOOTH LFO: 0 .. set (the curve of Bitcrusher::update)
                const float ff = (101.0f - ((float)b.dSmooth * sD_)) * 0.01f;
                sm = minf(ff * ff, 1.0f);
            }
            for (uint16_t n = 0; n < kN; n++) {
                e_.bPh += phInc;
                if (e_.bPh >= 0.99999f) {
                    e_.bPh = nWhole ? 0.0f : (e_.bPh - 1.0f);
                    float v = in_[n];
                    if (fold) {
                        const float span = maxf(lp, 1.0e-4f);
                        v = foldUnit(v / span) * span;
                    } else {
                        v = clampf(v, -lp, lp);
                    }
                    // digital silence (and the last -100 dB of a tail) stays 0: a mid-rise grid has no 0 level and
                    // would hum at +-step / 2
                    if (fabsf(v) < 1.0e-5f) {
                        e_.bHeld = 0.0f;
                    } else {
                        const float invStep = 1.0f / step;
                        const float kTop = floorf(invStep - 0.5f);  // highest level index: (kTop + 0.5) step <= 1
                        const float k = clampf(floorf(v * invStep), -kTop - 1.0f, kTop);
                        e_.bHeld = (k + 0.5f) * step;
                    }
                }
                e_.bLp += sm * (e_.bHeld - e_.bLp);
                out_[n] = e_.bLp;
                lp += dLim;
                step += dStep;
            }
        } break;

        default:
            memset(out_, 0, kN * sizeof(float));
            break;
    }
    (void)num_;
}

// An ON effect that stopped for silence: its LFO keeps turning (one block), as main ran it every sample
DSP_ITCM void effectIdleTick(EffectDsp& e_, const Effect& p_, float sB_) {
    switch (e_.type) {
        case EF_CHORUS: {
            const float rLo = kChorusRateDataLibrary[0].data;
            const float inc = (rLo + (sB_ * (p_.chorus.rate - rLo))) * (float)kN * kInvFs;
            e_.cPh[0] = wrap01(e_.cPh[0] + inc);
            e_.cPh[1] = wrap01(e_.cPh[1] + (inc * 0.75f));
        } break;
        case EF_FLANGER: {
            const float rLo = kFlangerRateDataLibrary[0].data;
            e_.fPh = wrap01(e_.fPh + ((rLo + (sB_ * (p_.flanger.rate - rLo))) * (float)kN * kInvFs));
        } break;
        case EF_PHASER: {
            const float rLo = kPhaserRateDataLibrary[0].data;
            e_.pPh = wrap01(e_.pPh + ((rLo + (sB_ * (p_.phaser.rate - rLo))) * (float)kN * kInvFs));
        } break;
        default: break;
    }
}

/* REVERB ---------------------------------------------------------------------*/

// linear read lag_ samples behind the write position w_ of a circular line of size_ samples
ALWAYSINLINE float revLineRead(const float* buf_, uint16_t size_, uint16_t w_, float lag_) {
    float pos = (float)w_ - lag_;
    if (pos < 0.0f) pos += (float)size_;
    int32_t i = (int32_t)pos;
    const float fr = pos - (float)i;
    if (i >= size_) i -= size_;  // pos + size can round up to size
    const int32_t j = (i + 1 >= size_) ? 0 : (i + 1);
    return buf_[i] + (fr * (buf_[j] - buf_[i]));
}

void reverbClear(ReverbDsp& r_) {
    r_.pre = (float*)(RAM_REVERB_ADDRESS);
    r_.sur = (float*)(RAM_REVERB_ADDRESS + ((uint32_t)kPreLine * 4));
    memset(r_.comb, 0, sizeof(r_.comb));
    memset(r_.combR, 0, sizeof(r_.combR));
    memset(r_.ap, 0, sizeof(r_.ap));
    memset(r_.apR, 0, sizeof(r_.apR));
    for (uint16_t k = 0; k < kPreLine; k++) r_.pre[k] = 0.0f;
    for (uint16_t k = 0; k < kSurLine; k++) r_.sur[k] = 0.0f;
    for (uint8_t k = 0; k < 8; k++) {
        r_.cW[k] = r_.cWR[k] = 0;
        r_.cDamp[k] = r_.cDampR[k] = 0.0f;
    }
    // modPh / modOff keep running (only lengths, no audio state)
    for (uint8_t k = 0; k < 4; k++) r_.aW[k] = r_.aWR[k] = 0;
    r_.preW = r_.surW = 0;
    r_.lowCutS.clear();
}

// sDecay_ / sDamp_ / sLowCut_: module LFO factors (1 = none). DECAY between 0 and the set value (the RT60 follows,
// smoothed 30 ms), DAMPING between none and the set value (back on 2026-11-27, user request).
// LOW CUT on the log axis between 20 Hz and the set frequency (nothing while OFF)
// sSur_ (2026-11-27): SURROUND between 0 and the set value; sPre_ unused (PREDELAY takes no LFO: each change crossfades)
DSP_ITCM void reverbRun(ReverbDsp& r_, const Reverb& p_, const float* in_, float* outL_, float* outR_, float sDecay_, float sDamp_, float sLowCut_, float sPre_, float sSur_) {
    // parameters: RT60 from SIZE and DECAY (reverbRt60, as the panel), comb lengths 60 .. 100 % from SIZE
    const float dScale = r_.scale.step(0.6f + (0.004f * (float)p_.size), blockCoef(50.0f));
    // RT60 from SIZE and DECAY together, as the old engine (comb feedback 0.70 + 0.15 SIZE + 0.13 DECAY at the mean
    // comb length): ~0.6 s at 0 / 0, ~2.4 s at SIZE 100 / DECAY 50, ~10.7 s at 100 / 100 (user decision 2026-11-26)
    const float rtT = reverbRt60(p_.size, (float)p_.decay * sDecay_);
    const bool rtMoving = fabsf(rtT - r_.rt60) > 1.0e-4f;
    if (rtMoving) r_.rt60 += blockCoef(30.0f) * (rtT - r_.rt60);
    if (rtMoving || (p_.decay != r_.lastDecay) || (p_.size != r_.lastSize) || (r_.scale.cur != r_.scale.next)) {
        r_.lastDecay = p_.decay;
        r_.lastSize = p_.size;
        const float rt = maxf(r_.rt60, 0.05f);
        for (uint8_t k = 0; k < 8; k++) {
            r_.fb[k] = powf(10.0f, (-3.0f * (float)kCombSize[k] * r_.scale.next) / (rt * kFs));
            r_.fbR[k] = powf(10.0f, (-3.0f * (float)kCombSizeR[k] * r_.scale.next) / (rt * kFs));
        }
    }
    const bool start = (r_.lastLowCut == 0xFF);
    {
        // DAMPING glides (30 ms) instead of stepping all comb low-passes at once; 0 = no damping
        const float dT = 0.005f * (float)p_.damping * sDamp_;
        if (start) r_.damp1 = dT;
        else if (fabsf(dT - r_.damp1) > 1.0e-5f) r_.damp1 += blockCoef(30.0f) * (dT - r_.damp1);
        else r_.damp1 = dT;
        r_.damp2 = 1.0f - r_.damp1;
    }
    // LOW CUT: the cutoff glides on the log axis (20 ms), OFF <-> on fades the high-pass in / out (10 ms)
    const bool lowCutOn = (p_.lowCut > 0);
    {
        const float lgT = lowCutOn ? (4.3219281f + (sLowCut_ * (log2f((float)kFilterFrequencyDataLibrary[p_.lowCut].data) - 4.3219281f))) : r_.lcLog;
        if (start) {
            r_.lcLog = lowCutOn ? lgT : 4.3219281f;
            r_.lcMix.reset(lowCutOn ? 1.0f : 0.0f);
            r_.lowCutS.clear();
            biquadDesign(r_.lowCut, BQ_HP, pow2(r_.lcLog), 0.707f);
        } else if (fabsf(lgT - r_.lcLog) > 1.0e-4f) {
            r_.lcLog += blockCoef(20.0f) * (lgT - r_.lcLog);
            biquadDesign(r_.lowCut, BQ_HP, pow2(r_.lcLog), 0.707f);
        }
    }
    float lcM = r_.lcMix.cur;
    const float dLcM = r_.lcMix.step(lowCutOn ? 1.0f : 0.0f, blockCoef(10.0f));
    const bool lowCutRun = !r_.lcMix.zero();
    if (!lowCutRun) r_.lowCutS.clear();
    // PREDELAY: a new value crossfades from the old read position to the new one (20 ms) instead of sliding it
    (void)sPre_;
    const float preT = clampf(kReverbPreDelayDataLibrary[p_.preDelay].data * kFs, 0.0f, (float)(kPreLine - 2));
    if (start) {
        r_.preA = r_.preB = preT;
        r_.preX = 1.0f;
    } else if ((r_.preX >= 1.0f) && (fabsf(preT - r_.preA) > 0.5f)) {
        r_.preB = preT;
        r_.preX = 0.0f;
    }
    const bool preFade = (r_.preX < 1.0f);
    constexpr float kPreFadeStep = 1.0f / (0.02f * kFs);
    if (start) r_.lastLowCut = 0;
    const float dSur = r_.surLag.step(clampf(kReverbSurroundDataLibrary[p_.surround].data * kFs * sSur_, 0.0f, (float)(kSurLine - 2)), blockCoef(30.0f));
    const float dWid = r_.width.step((float)p_.surround * 0.01f * sSur_, blockCoef(30.0f));
    float width = r_.width.cur;

    float scale = r_.scale.cur;
    float surLag = r_.surLag.cur;
    const float kIn = 0.015f;  // comb input scale (Freeverb fixed gain)

    // comb modulation targets of this block, ramped per sample (offset 0 .. 2 depth: the read lag stays below the length)
    float modOff[8], dMod[8];
    r_.modPh = wrap01(r_.modPh + (kCombModHz * (float)kN * kInvFs));
    for (uint8_t k = 0; k < 8; k++) {
        const float t = kCombModDepth * (1.0f + sin01(wrap01(r_.modPh + ((float)k * 0.125f))));
        modOff[k] = r_.modOff[k];
        dMod[k] = (t - modOff[k]) * kInvN;
        r_.modOff[k] = t;
    }

    for (uint16_t n = 0; n < kN; n++) {
        float x = in_[n];
        if (lowCutRun) {
            x += lcM * (biquad(r_.lowCut, r_.lowCutS, x) - x);
            lcM += dLcM;
        }

        // PREDELAY (two read positions while a change crossfades)
        r_.pre[r_.preW] = x;
        float pd = revLineRead(r_.pre, kPreLine, r_.preW, r_.preA);
        if (preFade) {
            pd += r_.preX * (revLineRead(r_.pre, kPreLine, r_.preW, r_.preB) - pd);
            r_.preX = minf(r_.preX + kPreFadeStep, 1.0f);
            if (r_.preX >= 1.0f) r_.preA = r_.preB;
        }
        if (++r_.preW >= kPreLine) r_.preW = 0;

        // 8 parallel damped combs per channel (the right set 23 samples longer, true stereo), fractional length (SIZE)
        // minus the modulation (the lag stays in 1 .. size - 1); the right set modulated half a cycle apart
        const float cin = pd * kIn;
        float sum = 0.0f;
        float sumR = 0.0f;
        float* cb = r_.comb;
        float* cbR = r_.combR;
        for (uint8_t k = 0; k < 8; k++) {
            const uint16_t size = kCombSize[k];
            const float lag = ((float)size * scale) - 1.0f - modOff[k];
            modOff[k] += dMod[k];
            float rp = (float)r_.cW[k] - lag;
            if (rp < 0.0f) rp += (float)size;
            int32_t a = (int32_t)rp;
            const float af = rp - (float)a;
            if (a >= size) a -= size;
            // Hermite read inside the feedback loop: a linear read under the modulation lost highs on every pass and
            // shortened long tails by ~15 %
            const int32_t am = (a == 0) ? (size - 1) : (a - 1);
            const int32_t b = (a + 1 >= size) ? 0 : (a + 1);
            const int32_t b2 = (b + 1 >= size) ? 0 : (b + 1);
            const float o = hermite4(cb[am], cb[a], cb[b], cb[b2], af);
            r_.cDamp[k] = (o * r_.damp2) + (r_.cDamp[k] * r_.damp1);
            cb[r_.cW[k]] = cin + (r_.cDamp[k] * r_.fb[k]);
            if (++r_.cW[k] >= size) r_.cW[k] = 0;
            sum += o;
            cb += size;
            // right comb (the modulation of comb (k + 4) & 7: half a cycle apart)
            const uint16_t sizeR = kCombSizeR[k];
            const float lagR = ((float)sizeR * scale) - 1.0f - modOff[(k + 4) & 7];
            float rpR = (float)r_.cWR[k] - lagR;
            if (rpR < 0.0f) rpR += (float)sizeR;
            int32_t aR = (int32_t)rpR;
            const float afR = rpR - (float)aR;
            if (aR >= sizeR) aR -= sizeR;
            const int32_t amR = (aR == 0) ? (sizeR - 1) : (aR - 1);
            const int32_t bR = (aR + 1 >= sizeR) ? 0 : (aR + 1);
            const int32_t b2R = (bR + 1 >= sizeR) ? 0 : (bR + 1);
            const float oR = hermite4(cbR[amR], cbR[aR], cbR[bR], cbR[b2R], afR);
            r_.cDampR[k] = (oR * r_.damp2) + (r_.cDampR[k] * r_.damp1);
            cbR[r_.cWR[k]] = cin + (r_.cDampR[k] * r_.fbR[k]);
            if (++r_.cWR[k] >= sizeR) r_.cWR[k] = 0;
            sumR += oR;
            cbR += sizeR;
        }

        // 4 serial all-pass diffusers per channel (the right one with spread lengths, fed by the right taps)
        float* ab = r_.ap;
        for (uint8_t k = 0; k < 4; k++) {
            const float bv = ab[r_.aW[k]];
            const float o = bv - sum;
            ab[r_.aW[k]] = sum + (bv * 0.5f);  // Freeverb all-pass feedback
            if (++r_.aW[k] >= kApSize[k]) r_.aW[k] = 0;
            sum = o;
            ab += kApSize[k];
        }
        float* abR = r_.apR;
        for (uint8_t k = 0; k < 4; k++) {
            const float bv = abR[r_.aWR[k]];
            const float o = bv - sumR;
            abR[r_.aWR[k]] = sumR + (bv * 0.5f);
            if (++r_.aWR[k] >= kApSizeR[k]) r_.aWR[k] = 0;
            sumR = o;
            abR += kApSizeR[k];
        }

        // SURROUND: the right channel moves from the left one (0, mono) to the decorrelated one (100) and is
        // delayed by up to 20 ms on top (Haas): the reverb opens into a wide stereo field
        r_.sur[r_.surW] = sum + (width * (sumR - sum));
        const float sr = revLineRead(r_.sur, kSurLine, r_.surW, surLag);
        if (++r_.surW >= kSurLine) r_.surW = 0;

        outL_[n] = sum;
        outR_[n] = sr;
        scale += dScale;
        surLag += dSur;
        width += dWid;
    }
}

// Fresh state: empty lines, smoothing at the set values (boot, tests)
void reverbStart(ReverbDsp& r_, const Reverb& p_) {
    reverbClear(r_);
    r_.scale.reset(0.6f + (0.004f * (float)p_.size));
    r_.surLag.reset(kReverbSurroundDataLibrary[p_.surround].data * kFs);
    r_.lastDecay = r_.lastSize = r_.lastDamp = r_.lastLowCut = 0xFF;
    r_.rt60 = reverbRt60(p_.size, p_.decay);
    r_.width.reset((float)p_.surround * 0.01f);
}

/* SYNTH ----------------------------------------------------------------------*/

void synthStartNote(SynthVoice& v_, int8_t semis_, uint32_t gate_, bool legato_, bool hold_) {
    v_.logTarget = v_.baseLog + ((float)semis_ * (1.0f / 12.0f));
    v_.gateLeft = gate_;
    v_.holdOn = hold_;
    v_.holdLeft = hold_ ? v_.holdSamples : 0;
    if (legato_) {
        // SLIDE: glide into the new pitch, no new attack. The note keeps holding if it slides on too, until
        // its gate ends otherwise; without a gate (a pad) it decays from where it is.
        v_.glideK = blockCoef(kSynthSlideMs * 0.33f);
        if (!hold_ && (gate_ == 0)) {
            v_.stage = ENV_DECAY;
            v_.decExp = 1.0f;
            v_.decU = 0.0f;
            v_.decPeak = v_.env;
        } else if (hold_ && (v_.stage != ENV_ATTACK)) {
            v_.stage = ENV_HOLD;  // a running ATTACK goes on and reaches HOLD itself (holdOn): it froze at its level
        }
        return;
    }
    v_.glideK = 0.0f;
    v_.logHz = v_.logTarget;
    v_.hz = pow2(v_.logHz);

    // envelope from its current value (no click on a retrigger)
    if (v_.attackSamples >= 1.0f) {
        v_.stage = ENV_ATTACK;
        v_.attInc = (1.0f - v_.env) / v_.attackSamples;
    } else {
        v_.stage = v_.holdOn ? ENV_HOLD : ENV_DECAY;
        v_.env = 1.0f;
    }
    v_.decExp = 1.0f;
    v_.decU = 0.0f;
    v_.decPeak = 1.0f;

    if (!v_.melodic) {
        // drums restart their sweep / bursts with the phase at 0 (punch)
        for (uint8_t k = 0; k < 8; k++) v_.ph[k] = 0.0f;
        v_.sweep = 1.0f;
        v_.click = 1.0f;
        v_.t = 0;
        v_.burst = 1.0f;
        v_.burstsLeft = 2;
        v_.nextBurst = v_.gap;
        v_.n1 = v_.n2 = 0.0f;
        v_.ns.clear();
        v_.dcX = v_.dcY = 0.0f;  // the dc blocker starts clean too (the voice was faded out before)
    }
    if (v_.engine == 9) {
        // PLUCK: excite the string with a burst of noise, BRIGHT = low-pass of the burst
        const float len = clampf(kFs / maxf(v_.hz, 22.0f), 2.0f, (float)(kPluckLine - 4));
        const uint16_t count = (uint16_t)len + 2;
        const float cb = 0.05f + (0.95f * clampf(v_.p[1], 0.0f, 1.0f));
        float nz = 0.0f;
        for (uint16_t k = 0; k < count; k++) {
            nz += cb * (v_.rng.next() - nz);
            v_.line[(uint16_t)(v_.lw - count + k) & kPluckMask] = nz;
        }
        v_.lPrev = 0.0f;
        v_.lNoise = 1.0f;
    }
}

}  // namespace

////////////////////////////////////////////////////////////////////////////////
/* Audio Block ---------------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

// Line-in input conditioning (unchanged from before the DSP step)
// Scale applied to the summed L+R input. 2^-32 maps a full-scale ADC pair to 1.0, which is
// the natural mapping and costs nothing in SNR - it undoes an attenuation rather than adding
// gain. The gate thresholds in Global.h are referenced to the signal after this scale, so
// changing it means scaling them by the same factor.
//   4.65661287e-10f = 2^-31, +6 dB          2.32830644e-10f = 2^-32, unity
//   1.16415322e-10f = 2^-33, the original >> 2 behaviour
#define LINE_IN_INPUT_SCALE 2.32830644e-10f
#define LINE_IN_LPF_COEF 0.643923f

DSP_ITCM void Controller::processAudioBlock(uint32_t* inputBuffer_, uint32_t* outputBuffer_) {
    /// @brief One I2S block: voices, parallel FILTER / EFFECT / REVERB routing, master EQ, output stage.

    const uint32_t blockCycleStart = cycleNow();

    // 0. I2S ERROR FLAG POLL
    // Count and clear overrun/underrun. The HAL never enables these interrupts, so polling
    // here is the only visibility; an rx overrun can permanently shift I2S word alignment.
    const uint32_t i2sStatus = SPI3->SR;
    if (i2sStatus & SPI_SR_OVR) {
        i2sOvrCount++;
        SPI3->IFCR = SPI_IFCR_OVRC;
        i2sRestart = true;  // the main loop restarts the stream (the alignment may have shifted)
    }
    if (i2sStatus & SPI_SR_UDR) {
        i2sUdrCount++;
        SPI3->IFCR = SPI_IFCR_UDRC;
    }

    if (menu == INIT_MENU) {
        memset(outputBuffer_, 0, kN * I2S_CHANNEL_COUNT * sizeof(uint32_t));
        return;
    }

    // the first block after the boot animation sets up the DSP state (reverb lines, PLUCK lines in SDRAM ...): a
    // one-time cost, not left in the CPU box (it showed as a MAGENTA flash after the boot animation, 2026-11-27)
    const bool initBlock = !g.init;
    if (initBlock) audio_initialize();

    // 0b. CONTINUOUS LFO WAVES: once per block, smoothed 8 ms (every continuous target reads these; 25 ms reached only
    // ~64 % of the depth at the fastest rates)
    for (uint8_t i = 0; i < kLfoLibrarySize; i++) {
        if (!lfoLibrary[i].active) {
            g.lfoSmInit[i] = false;
            continue;
        }
        const float w = lfo_wave(i, true);
        if (!g.lfoSmInit[i]) {
            g.lfoSm[i] = w;
            g.lfoJit[i] = lfoLibrary[i].cycleJitter;
            g.lfoSmInit[i] = true;
        } else {
            g.lfoSm[i] += blockCoef(8.0f) * (w - g.lfoSm[i]);
            g.lfoJit[i] += blockCoef(60.0f) * (lfoLibrary[i].cycleJitter - g.lfoJit[i]);
        }
    }
    {
        // 0c. MODULE LFO FACTORS (encoders 3 / 4 / 7 / 8 of FILTER / EFFECT / REVERB), smoothed 5 ms so assigning,
        // switching on / off or deleting an LFO glides even on targets without their own smoothing
        const uint8_t a[MF_COUNT] = {filter[0].lfoFreq, filter[0].lfoRes, filter[0].lfoDrive, filter[0].lfoMix,
                                     filter[1].lfoFreq, filter[1].lfoRes, filter[1].lfoDrive, filter[1].lfoMix,
                                     effect[0].lfoA, effect[0].lfoB, effect[0].lfoRev, effect[0].lfoMix,
                                     effect[1].lfoA, effect[1].lfoB, effect[1].lfoRev, effect[1].lfoMix,
                                     reverb.lfoDecay, reverb.lfoDamp, reverb.lfoLowCut, reverb.lfoMix,
                                     filter[0].lfoSlope, filter[0].lfoEnv, filter[1].lfoSlope, filter[1].lfoEnv,
                                     effect[0].lfoC, effect[0].lfoD, effect[1].lfoC, effect[1].lfoD, reverb.lfoPre, reverb.lfoSur};
        const float k = blockCoef(5.0f);
        for (uint8_t i = 0; i < MF_COUNT; i++) {
            const float t = lfo_scale(a[i]);
            g.modF[i] = g.modInit ? (g.modF[i] + (k * (t - g.modF[i]))) : t;
        }
        g.modInit = true;
    }

    // 1. SOURCES
    bool live[kSources];
    for (uint8_t i = 0; i < kLayerLibrarySize; i++) {
        // after a SAMPLE / SYNTH switch the voice of the old source fades out next to the new one (it was cut)
        float tail[kN];
        if (layerIsSynth(i)) {
            live[i] = audio_synthVoice(i, g.src[i]);
            if (layerPlayData[i].activeBeatPlayData.active) {  // the sample hit fades (layerInst_setSource started it)
                if (!live[i]) memset(g.src[i], 0, sizeof(g.src[i]));
                if (audio_sampleVoice(i, tail)) {
                    for (uint16_t n = 0; n < kN; n++) g.src[i][n] += tail[n];
                    live[i] = true;
                }
            }
        } else {
            live[i] = audio_sampleVoice(i, g.src[i]);
            SynthVoice& sv = g.synth[i];
            if (sv.active && (sv.stage != ENV_OFF)) {
                sv.arpCount = 1;  // no further arp step restarts the released note (2026-11-29 review)
                if (sv.stage != ENV_RELEASE) {  // a synth note left behind: a 5 ms release
                    sv.stage = ENV_RELEASE;
                    sv.relMul = decayMul(5.0f);
                    sv.gateLeft = 0;
                }
                if (!live[i]) memset(g.src[i], 0, sizeof(g.src[i]));
                if (audio_synthVoice(i, tail)) {
                    for (uint16_t n = 0; n < kN; n++) g.src[i][n] += tail[n];
                    live[i] = true;
                }
            } else {
                sv.active = false;
                sv.stage = ENV_OFF;
            }
        }
    }
#if DSP_LAYER_ONLY
    live[kSrcMetro] = false;
    live[kSrcLineIn] = false;
    (void)inputBuffer_;
#else
    live[kSrcMetro] = audio_metronome(g.src[kSrcMetro]);
    live[kSrcLineIn] = audio_lineIn(inputBuffer_, g.src[kSrcLineIn]);
#endif

    // 2. MODULE STATE OF THIS BLOCK
#if DSP_LAYER_ONLY
    const bool f1On = false, f2On = false, e1On = false, e2On = false, revOn = false;
#else
    const bool f1On = filter[0].active;
    const bool f2On = filter[1].active;
    const bool e1On = effect[0].active;
    const bool e2On = effect[1].active;
    const bool revOn = reverb.active;
#endif
    // MODULE LFOs on encoders 3 / 4 / 7 / 8 (MIX here; FILTER FREQ / RES / DRIVE, EFFECT A / B, REVERB DECAY / DAMPING / LOW CUT in their run functions), read once per block: they scale the value (between
    // (1 - DEPTH) x value and value), so the set value is the top and nothing is clipped (an added +-50 % was cut
    // at 0 / 100 and sounded abrupt)
    const float lfoF1 = g.modF[MF_F1 + 3], lfoF2 = g.modF[MF_F2 + 3];
    const float lfoE1Mix = g.modF[MF_E1 + 3], lfoE2Mix = g.modF[MF_E2 + 3];
    const float lfoE1Rev = g.modF[MF_E1 + 2], lfoE2Rev = g.modF[MF_E2 + 2];
    const float lfoRev = g.modF[MF_REV + 3];
    // ACTIVE fades (kModuleFadeMs, smoothstep): the module's sends and return follow act[], not the switch itself
    float act[MA_COUNT];
    {
        const bool on[MA_COUNT] = {f1On, f2On, e1On, e2On, revOn};
        const float stepT = ((float)kN * kInvFs * 1000.0f) / kModuleFadeMs;
        for (uint8_t k = 0; k < MA_COUNT; k++) {
            g.actT[k] = on[k] ? minf(g.actT[k] + stepT, 1.0f) : maxf(g.actT[k] - stepT, 0.0f);
            const float t = g.actT[k];
            act[k] = t * t * (3.0f - (2.0f * t));
        }
    }
    // dry duck of the two effects (the MIX law of their type; the sends carry the ACTIVE fade). The type the ENGINE
    // runs and its TYPE fade (last block), not the type set in the menu: during a TYPE change the dry comes back while
    // the old return fades out and goes down again with the new one (2026-11-27: it followed the new type at once,
    // a -12 dB hole for ~120 ms from DELAY to OVERDRIVE, a bump the other way)
    const float m1 = effectDuck(g.fx[0].type, effectMix(effect[0], g.fx[0].type) * lfoE1Mix) * sCurve(g.fx[0].fade);
    const float m2 = effectDuck(g.fx[1].type, effectMix(effect[1], g.fx[1].type) * lfoE2Mix) * sCurve(g.fx[1].fade);

    // 3. SEND MATRIX: every source into 4 destinations x 4 filter splits, smoothed (5 ms) and ramped
    memset(g.bus, 0, sizeof(g.bus));
    memset(g.used, 0, sizeof(g.used));
    const float kSendCoef = blockCoef(10.0f);  // sends, MIX, returns, ACTIVE: 10 ms (5 ms still showed a slope step on full jumps)
    for (uint8_t s = 0; s < kSources; s++) {
        // sends of this source in 0..1: FILTER 1, FILTER 2, EFFECT 1, EFFECT 2, REVERB
        float a = 0.0f, b = 0.0f, e1 = 0.0f, e2 = 0.0f, r = 0.0f;
        if (s < kLayerLibrarySize) {
            // the send levels and their LFOs are read every block (continuous LFO); silent layers skip the reads
            const Layer& l = layerLibrary[s];
            if (live[s]) {
                const float jit = layerIsSynth(s) ? g.synth[s].jitter : layerPlayData[s].activeBeatPlayData.jitter;
                r = pct((float)l.sendReverb + (100.0f * lfo_value(l.lfoReverb, jit)));
                a = pct((float)l.sendFilter1 + (100.0f * lfo_value(l.lfoFilter1, jit)));
                b = pct((float)l.sendFilter2 + (100.0f * lfo_value(l.lfoFilter2, jit)));
                e1 = pct((float)l.sendEffect1 + (100.0f * lfo_value(l.lfoEffect1, jit)));
                e2 = pct((float)l.sendEffect2 + (100.0f * lfo_value(l.lfoEffect2, jit)));
            } else {
                r = pct(l.sendReverb);
                a = pct(l.sendFilter1);
                b = pct(l.sendFilter2);
                e1 = pct(l.sendEffect1);
                e2 = pct(l.sendEffect2);
            }
        } else if (s == kSrcMetro) {
            r = pct(metronome.reverb);  // the metronome goes dry + REVERB %
        } else {
            // LINE ROUTE: the entry point of the old serial chain, as sends of the parallel structure
            switch (mixer.liMixerInMode) {
                case MIXER_IN_EQ:
                case MIXER_IN_FILTER_0: a = b = e1 = e2 = r = 1.0f; break;
                case MIXER_IN_FILTER_1: b = e1 = e2 = r = 1.0f; break;
                case MIXER_IN_EFFECT_0: e1 = e2 = r = 1.0f; break;
                case MIXER_IN_EFFECT_1: e2 = r = 1.0f; break;
                case MIXER_IN_REVERB: r = 1.0f; break;
                default: break;  // SEND: dry only
            }
        }
        a *= act[MA_F1];
        b *= act[MA_F2];
        e1 *= act[MA_E1];
        e2 *= act[MA_E2];
        r *= act[MA_REV];
        const float dry = 1.0f - maxf(e1 * m1, e2 * m2);  // decision (b)
        // REVERB % sends the dry part only (2026-11-26): the effected part reaches the reverb through the
        // EFFECT REVERB send (default 100), so the reverb hears the mix you hear, as the old serial chain did
        const float gd[D_COUNT] = {dry, e1, e2, r * dry};
        const float sp[S_COUNT] = {(1.0f - a) * (1.0f - b), a * (1.0f - b), (1.0f - a) * b, a * b};

        SourceMix& mx = g.mix[s];
        for (uint8_t d = 0; d < D_COUNT; d++) {
            for (uint8_t k = 0; k < S_COUNT; k++) {
                Smooth& w = mx.w[d][k];
                const float target = gd[d] * sp[k];
                if (!live[s] || !g.wasLive[s]) {
                    // silent source: jump, nothing can click; its first live block too, so a hit starts at the
                    // send of this moment (with its LFO), not gliding from the LFO-less value (2026-11-27)
                    w.reset(target);
                    if (!live[s]) continue;
                }
                const float dw = w.step(target, kSendCoef);
                if ((w.cur == 0.0f) && (w.next == 0.0f)) continue;
                mixRamp(g.bus[d][k], g.src[s], w.cur, dw);
                g.used[d][k] = true;
            }
        }
    }

    for (uint8_t s = 0; s < kSources; s++) g.wasLive[s] = live[s];

    // 4. FILTER 1 / 2 (per destination: FIL-1 on a(1-b), FIL-1 then FIL-2 on ab, FIL-2 on (1-a)b)
    {
        // ENV followers read the inputs of their filter
        float pk1 = 0.0f, pk2 = 0.0f;
        for (uint8_t d = 0; d < D_COUNT; d++) {
            if (g.used[d][S_F1] || g.used[d][S_F12]) {
                for (uint16_t n = 0; n < kN; n++) pk1 = maxf(pk1, fabsf(g.bus[d][S_F1][n] + g.bus[d][S_F12][n]));
            }
            if (g.used[d][S_F2] || g.used[d][S_F12]) {
                for (uint16_t n = 0; n < kN; n++) pk2 = maxf(pk2, fabsf(g.bus[d][S_F2][n] + g.bus[d][S_F12][n]));
            }
        }
        if (filterUpdate(g.fil[0], filter[0], pk1, g.modF[MF_F1], g.modF[MF_F1 + 1], g.modF[MF_F1 + 2], g.modF[MF_F1X], g.modF[MF_F1X + 1])) {
            for (uint8_t d = 0; d < D_COUNT; d++) {
                filterSwapInst(g.f1[d][0]);
                filterSwapInst(g.f1[d][1]);
            }
        }
        if (filterUpdate(g.fil[1], filter[1], pk2, g.modF[MF_F2], g.modF[MF_F2 + 1], g.modF[MF_F2 + 2], g.modF[MF_F2X], g.modF[MF_F2X + 1])) {
            for (uint8_t d = 0; d < D_COUNT; d++) filterSwapInst(g.f2[d]);
        }
        const float dMix1 = g.fil[0].mix.step((float)filter[0].mix * 0.01f * lfoF1, kSendCoef);
        const float dMix2 = g.fil[1].mix.step((float)filter[1].mix * 0.01f * lfoF2, kSendCoef);

        for (uint8_t d = 0; d < D_COUNT; d++) {
            float* out = g.bus[d][S_NONE];
            // FIL-1 alone
            FilterInst& fa = g.f1[d][0];
            if (filterActive(fa, g.used[d][S_F1])) {
                filterRun(g.fil[0], fa, g.bus[d][S_F1], g.fil[0].mix.cur, dMix1);
                for (uint16_t n = 0; n < kN; n++) out[n] += g.bus[d][S_F1][n];
                g.used[d][S_NONE] = true;
            }
            // FIL-1 into FIL-2
            FilterInst& fb = g.f1[d][1];
            if (filterActive(fb, g.used[d][S_F12])) {
                filterRun(g.fil[0], fb, g.bus[d][S_F12], g.fil[0].mix.cur, dMix1);
                for (uint16_t n = 0; n < kN; n++) g.bus[d][S_F2][n] += g.bus[d][S_F12][n];
                g.used[d][S_F2] = true;
            }
            // FIL-2
            FilterInst& f2 = g.f2[d];
            if (filterActive(f2, g.used[d][S_F2])) {
                filterRun(g.fil[1], f2, g.bus[d][S_F2], g.fil[1].mix.cur, dMix2);
                for (uint16_t n = 0; n < kN; n++) out[n] += g.bus[d][S_F2][n];
                g.used[d][S_NONE] = true;
            }
        }
    }

    // 5. EFFECT 1 / 2: wet only, return = MIX, REV send from the return
    float* revIn = g.bus[D_REV][S_NONE];
    float* mono = g.bus[D_DRY][S_NONE];
    const float tempo = (rhythm.tempoFine > 1.0f) ? rhythm.tempoFine : (float)rhythm.tempo;
    for (uint8_t e = 0; e < kEffectLibrarySize; e++) {
        EffectDsp& fx = g.fx[e];
        Effect& p = effect[e];
        const bool on = (e == 0) ? e1On : e2On;
        const bool input = g.used[e + 1][S_NONE];

        const float actE = act[(e == 0) ? MA_E1 : MA_E2];
        // reset on (re)activation once the old sound is gone (ON again during the OFF fade goes on from where it
        // is); TYPE change: fade out, switch, fade in
        if (on && !fx.wasActive && fx.ret.zero()) {
            effectReset(fx);
            fx.type = (p.type < kSubEffectLibrarySize) ? p.type : 0;
            fx.fade = 1.0f;  // the ACTIVE fade (act) brings it in; no TYPE fade on top (2026-11-27)
        }
        fx.wasActive = on;
        // TYPE change: the return fades out (S-curve over kEffectFadeBlocks, followed exactly), the engine switches
        // once it is silent, then fades back in; the dry duck follows the same curve (dry back while no effect)
        const uint8_t wantType = (p.type < kSubEffectLibrarySize) ? p.type : 0;
        float fadeTarget = 1.0f;
        if (wantType != fx.type) {
            fadeTarget = 0.0f;
            if ((fx.fade <= 0.0f) && (fx.ret.next < 1.0e-4f)) {
                effectReset(fx);
                fx.type = wantType;
                fx.ret.reset(0.0f);
                fadeTarget = 1.0f;
            }
        }
        // towards 0 or 1 (at 1 with a target of 1 it stays: the old "target > fade" test stepped it down every other
        // block, a block-rate wobble of the return; 2026-11-27)
        fx.fade = (fadeTarget > 0.5f) ? minf(fx.fade + (1.0f / kEffectFadeBlocks), 1.0f) : maxf(fx.fade - (1.0f / kEffectFadeBlocks), 0.0f);

        const float lfoMx = (e == 0) ? lfoE1Mix : lfoE2Mix;
        const float retTarget = effectWet(fx.type, effectMix(p, fx.type) * lfoMx) * sCurve(fx.fade) * actE;
        // during a TYPE change the return follows the 10 ms fade exactly (the smoothing tail held the switch ~100 ms)
        const float dRet = fx.ret.step(retTarget, ((fx.fade < 1.0f) || (fadeTarget < 1.0f)) ? 1.0f : kSendCoef);
        const float dRev = fx.rev.step(effectRev(p, fx.type) * ((e == 0) ? lfoE1Rev : lfoE2Rev) * actE, kSendCoef);

        // an ON effect without input stops once its output has been silent for a while (delay repeats included)
        if (input) {
            fx.idle = 0;
            fx.running = true;
        } else if (fx.idle < 0xFFFF) {
            fx.idle++;
        }
        if (!fx.running || (!input && fx.ret.zero() && !on)) {
            if (on) effectIdleTick(fx, p, g.modF[((e == 0) ? MF_E1 : MF_E2) + 1]);  // the LFO keeps turning while the effect waits for input
            continue;
        }

        const uint8_t mx = (e == 0) ? MF_E1X : MF_E2X;
        effectRun(fx, p, e, g.bus[e + 1][S_NONE], g.fxOut[e], tempo, g.modF[(e == 0) ? MF_E1 : MF_E2], g.modF[((e == 0) ? MF_E1 : MF_E2) + 1], g.modF[mx], g.modF[mx + 1]);
        {
            // stop only after the output has been silent longer than a DELAY TIME (echo gaps are silent too);
            // the lines then restart empty, so old content never comes back at the wrong time
            float pk = 0.0f;
            for (uint16_t n = 0; n < kN; n++) pk = maxf(pk, fabsf(g.fxOut[e][n]));
            fx.silent = (pk < 1.0e-6f) ? (uint16_t)((fx.silent < 0xFFFF) ? (fx.silent + 1) : fx.silent) : 0;
            const uint32_t need = kReverbQuietBlocks + ((fx.type == EF_DELAY) ? ((uint32_t)(maxf(fx.dLagA, fx.dLagB) * kInvN) + 1) : 0);
            if (!input && (fx.idle > kReverbQuietBlocks) && (fx.silent > need)) {
                effectReset(fx, false);
                fx.running = false;
            }
        }

        float rt = fx.ret.cur;
        float rv = fx.rev.cur;
        const float* w = g.fxOut[e];
        for (uint16_t n = 0; n < kN; n++) {
            const float y = w[n] * rt;
            mono[n] += y;
            revIn[n] += y * rv;
            rt += dRet;
            rv += dRev;
        }
        if (rv > 0.0f || fx.rev.cur > 0.0f) g.used[D_REV][S_NONE] = true;
    }

    // 6. REVERB: LOW CUT, PREDELAY, combs, all-pass, SURROUND; return equal power
    {
        ReverbDsp& rv = g.rev;
        if (revOn && !rv.wasActive && rv.ret.zero()) {  // ON again during the OFF fade: the tail goes on
            reverbClear(rv);
            rv.running = false;
        }
        rv.wasActive = revOn;
        const float revMix = (float)reverb.mix * 0.01f * lfoRev;
        const float retTarget = sin01(0.25f * revMix) * act[MA_REV];  // sin(MIX pi / 2) x ACTIVE fade
        const float dRet = rv.ret.step(retTarget, kSendCoef);
        float inPeak = 0.0f;
        if (g.used[D_REV][S_NONE]) {
            for (uint16_t n = 0; n < kN; n++) inPeak = maxf(inPeak, fabsf(revIn[n]));
        }
        if (inPeak > 1.0e-7f) {
            rv.quiet = 0;
            rv.running = true;
        } else if (rv.running && (++rv.quiet > kReverbQuietBlocks)) {
            // tail over: the lines hold only silence, stop until the next input
            float outPeak = 0.0f;
            for (uint16_t n = 0; n < kN; n++) outPeak = maxf(outPeak, fabsf(g.revL[n]));
            if (outPeak < 1.0e-6f) rv.running = false;
        }
        if (rv.running && (!rv.ret.zero() || revOn)) {
            if (!g.used[D_REV][S_NONE]) memset(revIn, 0, kN * sizeof(float));
            reverbRun(rv, reverb, revIn, g.revL, g.revR, g.modF[MF_REV], g.modF[MF_REV + 1], g.modF[MF_REV + 2], g.modF[MF_REVX], g.modF[MF_REVX + 1]);
            float rt = rv.ret.cur;
            for (uint16_t n = 0; n < kN; n++) {
                g.outL[n] = mono[n] + (g.revL[n] * rt);
                g.outR[n] = mono[n] + (g.revR[n] * rt);
                rt += dRet;
            }
        } else {
            memset(g.revL, 0, sizeof(g.revL));
            memcpy(g.outL, mono, kN * sizeof(float));
            memcpy(g.outR, mono, kN * sizeof(float));
        }
    }

    // 7. MASTER EQ (stereo), ACTIVE crossfades in 10 ms
#if !DSP_LAYER_ONLY
    {
        EqDsp& q = g.eq;
        // ACTIVE: S-curve over kModuleFadeMs like FILTER / EFFECT / REVERB (was 10 ms), ramped per sample
        const float stepT = ((float)kN * kInvFs * 1000.0f) / kModuleFadeMs;
        q.wetT = eq.active ? minf(q.wetT + stepT, 1.0f) : maxf(q.wetT - stepT, 0.0f);
        const float dWet = q.wet.step(q.wetT * q.wetT * (3.0f - (2.0f * q.wetT)), 1.0f);
        if (!q.wet.zero()) {
            const uint8_t fIdx[6] = {eq.freqLowShelf, eq.freqHighShelf, eq.freqPeak[0], eq.freqPeak[1], eq.freqPeak[2], eq.freqPeak[3]};
            const uint8_t gIdx[6] = {eq.gainLowShelf, eq.gainHighShelf, eq.gainPeak[0], eq.gainPeak[1], eq.gainPeak[2], eq.gainPeak[3]};
            const float qPeak = kEqQDataLibrary[eq.q].data;
            const float c = blockCoef(15.0f);
            float dryL[kN], dryR[kN];
            memcpy(dryL, g.outL, sizeof(dryL));
            memcpy(dryR, g.outR, sizeof(dryR));
            for (uint8_t k = 0; k < 6; k++) {
                EqBand& bd = q.band[k];
                if (!q.init || (fIdx[k] != bd.lastF)) {
                    bd.lastF = fIdx[k];
                    bd.ltCache = log2f(kEqFreqDataLibrary[fIdx[k]].data);
                }
                const float lt = bd.ltCache;
                const float dt = (float)kEqGainDataLibrary[gIdx[k]].data;
                const float qt = (k < 2) ? 0.707f : qPeak;
                if (!q.init) {
                    bd.logHz = lt;
                    bd.db = dt;
                    bd.q = qt;
                    bd.s[0].clear();
                    bd.s[1].clear();
                    bd.on = false;
                }
                const bool moving = (fabsf(lt - bd.logHz) > 1.0e-4f) || (fabsf(dt - bd.db) > 1.0e-3f) || (fabsf(qt - bd.q) > 1.0e-4f);
                if (moving || !q.init) {
                    bd.logHz += c * (lt - bd.logHz);
                    bd.db += c * (dt - bd.db);
                    bd.q += c * (qt - bd.q);
                    if (fabsf(dt - bd.db) <= 1.0e-3f) bd.db = dt;
                    biquadDesign(bd.c, (k == 0) ? BQ_LSHELF : ((k == 1) ? BQ_HSHELF : BQ_PEAK), pow2(bd.logHz), bd.q, bd.db);
                }
                const bool on = (fabsf(bd.db) > 1.0e-3f);
                if (!on) {
                    if (bd.on) {
                        bd.s[0].clear();
                        bd.s[1].clear();
                    }
                    bd.on = false;
                    continue;
                }
                bd.on = true;
                for (uint16_t n = 0; n < kN; n++) {
                    g.outL[n] = biquad(bd.c, bd.s[0], g.outL[n]);
                    g.outR[n] = biquad(bd.c, bd.s[1], g.outR[n]);
                }
            }
            q.init = true;
            float w = q.wet.cur;
            if ((w != 1.0f) || (dWet != 0.0f)) {
                for (uint16_t n = 0; n < kN; n++) {
                    g.outL[n] = dryL[n] + (w * (g.outL[n] - dryL[n]));
                    g.outR[n] = dryR[n] + (w * (g.outR[n] - dryR[n]));
                    w += dWet;
                }
            }
        }
    }
#endif

    // 7b. SAFETY NET: a non-finite value (none is known to occur) would latch in the filter / effect / reverb / EQ /
    // synth states and keep the output silent until a reboot. The output's exponent bits are tested once per block
    // (-ffast-math removes isnan); on a hit every DSP state is cleared and the block goes out silent (2026-11-27).
    {
        uint32_t bad = 0;
        for (uint16_t n = 0; n < kN; n++) {
            uint32_t uL, uR;
            memcpy(&uL, &g.outL[n], 4);
            memcpy(&uR, &g.outR[n], 4);
            bad |= (uint32_t)((uL & 0x7F800000u) == 0x7F800000u) | (uint32_t)((uR & 0x7F800000u) == 0x7F800000u);
        }
        if (bad) {
            for (uint8_t d = 0; d < D_COUNT; d++) {
                filterClear(g.f1[d][0]);
                filterClear(g.f1[d][1]);
                filterClear(g.f2[d]);
            }
            for (uint8_t e = 0; e < 2; e++) {
                effectReset(g.fx[e]);
                g.fx[e].ret.reset(0.0f);
                g.fx[e].rev.reset(0.0f);
            }
            reverbClear(g.rev);
            for (uint8_t b = 0; b < 6; b++) {
                g.eq.band[b].s[0].clear();
                g.eq.band[b].s[1].clear();
            }
            for (uint8_t i = 0; i < kLayerLibrarySize; i++) {
                g.synth[i].active = false;
                g.synth[i].stage = ENV_OFF;
                g.synth[i].env = 0.0f;
                for (uint16_t k = 0; k < kPluckLine; k++) g.synth[i].line[k] = 0.0f;
            }
            memset(g.outL, 0, sizeof(g.outL));
            memset(g.outR, 0, sizeof(g.outR));
            memset(g.limL, 0, sizeof(g.limL));
            memset(g.limR, 0, sizeof(g.limR));
            g.limPk = 0.0f;
            dspRecoverCount++;
        }
    }

    // 8. OUTPUT STAGE
    audio_output(g.outL, g.outR, outputBuffer_);

    // 9. AUDIO LOAD MEASUREMENT (not the one-time setup block)
    const uint32_t blockCycles = cycleSince(blockCycleStart);
    if (!initBlock && (blockCycles > audioLoadMaxCycles)) audioLoadMaxCycles = blockCycles;
}

void Controller::audio_buildTables() {
    /// @brief Boot (main loop context, before the audio interrupt): the half kernel of the band-limited pitch-up read,
    /// sinc(u) x Kaiser(beta 8) over u = 0 .. kSincZ zero crossings at kSincRes points each, 0 past the end.
    const double beta = 8.0;
    auto besselI0 = [](double x_) -> double {
        double sum = 1.0;
        double term = 1.0;
        for (int k = 1; k < 30; k++) {
            const double h = x_ / (2.0 * (double)k);
            term *= h * h;
            sum += term;
        }
        return sum;
    };
    const double i0b = besselI0(beta);
    for (int32_t i = 0; i <= kSincLen; i++) {
        const double u = (double)i / (double)kSincRes;
        const double pu = 3.14159265358979323846 * u;
        const double sinc = (i == 0) ? 1.0 : (sin(pu) / pu);
        const double r = u / (double)kSincZ;
        const double w = besselI0(beta * sqrt(fmax(0.0, 1.0 - (r * r)))) / i0b;
        g.sinc[i] = (float)(sinc * w);
    }
    g.sinc[kSincLen] = 0.0f;
    g.sinc[kSincLen + 1] = 0.0f;
}

void Controller::audio_initialize() {
    /// @brief First audio block: the DSP state in DTCM (zero at boot) gets its non-zero start values.

    for (uint8_t f = 0; f < 2; f++) {
        g.fil[f].logHz = log2f((float)kFilterFrequencyDataLibrary[filter[f].frequency].data);
        g.fil[f].lastHz = -1.0f;
        g.fil[f].lastType = 0xFF;
        g.fil[f].mix.reset((float)filter[f].mix * 0.01f);
        g.fil[f].xfOn = false;
        g.fil[f].xf = 1.0f;
        g.fil[f].xw0 = g.fil[f].xw1 = 1.0f;
        g.fil[f].q = kFilterResonanceDataLibrary[filter[f].resonance].data;
        g.fil[f].drv.reset((float)filter[f].drive);
    }
    for (uint8_t d = 0; d < D_COUNT; d++) {
        g.f1[d][0].idle = g.f1[d][1].idle = g.f2[d].idle = kFilterStopped;
    }
    for (uint8_t e = 0; e < 2; e++) {
        effectReset(g.fx[e]);
        g.fx[e].type = (effect[e].type < kSubEffectLibrarySize) ? effect[e].type : 0;
        g.fx[e].fade = 1.0f;
        g.fx[e].inRamp = 1.0f;
        g.fx[e].wasActive = effect[e].active;
        g.fx[e].dLagA = g.fx[e].dLagB = 1.0f;
        g.fx[e].cLag.reset(effect[e].chorus.time * kFs);
        g.fx[e].cDepth.reset(effect[e].chorus.depth);
        g.fx[e].fLag.reset(effect[e].flanger.time * kFs);
        g.fx[e].fWidth.reset(effect[e].flanger.width);
    }
    reverbStart(g.rev, reverb);
    g.rev.wasActive = reverb.active;
    // ACTIVE fades start where the modules are (no fade at boot)
    g.actT[MA_F1] = filter[0].active ? 1.0f : 0.0f;
    g.actT[MA_F2] = filter[1].active ? 1.0f : 0.0f;
    g.actT[MA_E1] = effect[0].active ? 1.0f : 0.0f;
    g.actT[MA_E2] = effect[1].active ? 1.0f : 0.0f;
    g.actT[MA_REV] = reverb.active ? 1.0f : 0.0f;
    g.eq.init = false;
    g.eq.wet.reset(eq.active ? 1.0f : 0.0f);
    g.eq.wetT = eq.active ? 1.0f : 0.0f;
    g.limGain = 1.0f;
    for (uint8_t v = 0; v < kLayerLibrarySize; v++) {
        g.synth[v].rng.seed(0x1234567u + (v * 7919u));
        g.synth[v].stage = ENV_OFF;
        g.synth[v].active = false;
        g.synth[v].line = (float*)(RAM_PLUCK_ADDRESS + ((uint32_t)v * kPluckLineSize * 4));
        for (uint16_t k = 0; k < kPluckLine; k++) g.synth[v].line[k] = 0.0f;
        g.synth[v].lw = 0;
    }
    g.init = true;
}

////////////////////////////////////////////////////////////////////////////////
/* Sources --------------------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

DSP_ITCM bool Controller::audio_lineIn(const uint32_t* inputBuffer_, float* out_) {
    /// @brief Line-in: dc blocker, light low-pass, downward expander, LINE IN volume (unchanged chain).

    // MUTE fades over 5 ms (7 blocks) instead of cutting (2026-11-27); once silent the states are cleared, so the next
    // enable does not ring the dc blocker or start with the expander already open
    const float liG0 = g.liMuteG;
    g.liMuteG = mixer.liMute ? maxf(g.liMuteG - (1.0f / 7.0f), 0.0f) : minf(g.liMuteG + (1.0f / 7.0f), 1.0f);
    if (mixer.liMute && (liG0 <= 0.0f)) {
        g.lineInDcX = g.lineInDcY = g.lineInLp1 = g.lineInLp2 = g.lineInEnv = g.lineInGate = 0.0f;
        g.lineInHold = 0;
        return false;
    }
    float liG = liG0;
    const float dLiG = (g.liMuteG - liG0) * kInvN;
    // LINE IN / MASTER volume ramped over the block: a step of either was a gain step on continuous audio (2026-11-27)
    const float volT = mixer.masterVolumeFloat * kMixerLiVolumeDataLibrary[mixer.liVolume].data;
    float vol = g.liVol;
    const float dVol = (volT - vol) * kInvN;
    g.liVol = volT;
    for (uint16_t i = 0; i < kN; i++) {
        const int32_t rawL = (int32_t)inputBuffer_[i * 2];
        const int32_t rawR = (int32_t)inputBuffer_[(i * 2) + 1];
        const float raw = ((float)rawL + (float)rawR) * LINE_IN_INPUT_SCALE;

        // dc blocker, ~5 Hz (the pole was 0.995: ~35 Hz, the line-in lost its bass; 2026-11-27)
        float x = raw - g.lineInDcX + (0.99929f * g.lineInDcY);
        g.lineInDcX = raw;
        g.lineInDcY = x;

        // one-pole low-pass
        g.lineInLp1 += LINE_IN_LPF_COEF * (x - g.lineInLp1);
        x = g.lineInLp1;

        // downward expander with hold
        const float ax = fabsf(x);
        g.lineInEnv = (ax > g.lineInEnv) ? ((g.lineInEnv * 0.95f) + (ax * 0.05f)) : ((g.lineInEnv * 0.9995f) + (ax * 0.0005f));
        if (g.lineInEnv > LINE_IN_GATE_THRESH_OPEN) {
            g.lineInHold = LINE_IN_GATE_HOLD_SAMPLES;
        } else if (g.lineInHold > 0) {
            g.lineInHold--;
        }
        float target;
        if ((g.lineInHold > 0) || (g.lineInEnv >= LINE_IN_GATE_THRESH_OPEN)) {
            target = 1.0f;
        } else if (g.lineInEnv <= LINE_IN_GATE_THRESH_CLOSE) {
            target = LINE_IN_GATE_FLOOR_GAIN;
        } else {
            const float frac = (g.lineInEnv - LINE_IN_GATE_THRESH_CLOSE) / (LINE_IN_GATE_THRESH_OPEN - LINE_IN_GATE_THRESH_CLOSE);
            target = LINE_IN_GATE_FLOOR_GAIN + ((1.0f - LINE_IN_GATE_FLOOR_GAIN) * frac);
        }
        if (target > g.lineInGate) {
            g.lineInGate = minf(target, g.lineInGate + LINE_IN_GATE_ATTACK);
        } else {
            g.lineInGate += (target - g.lineInGate) * (1.0f - LINE_IN_GATE_RELEASE_COEF);
        }
        liG += dLiG;
        vol += dVol;
        out_[i] = clampf(x * g.lineInGate * vol * liG, -1.0f, 1.0f);
    }
    return true;
}

DSP_ITCM bool Controller::audio_metronome(float* out_) {
    /// @brief Metronome click, PITCH -12 .. +12 semitones (interpolated read); REVERB % in the send matrix.

    if (!metroPlayData.active) return false;
    const float rate = exp2f(((float)metronome.pitch - (float)kMetroPitchZero) * (1.0f / 12.0f));
    const int16_t* data = kMetronomeDataLibrary[metroPlayData.sample][metroPlayData.barMeasure];
    const float last = (float)metroPlayData.counterMax;
    float pos = metroPlayData.position;
    uint16_t n = 0;
    for (; n < kN; n++) {
        if (pos >= last) break;
        const uint32_t i = (uint32_t)pos;
        const float fr = pos - (float)i;
        const uint32_t lastI = metroPlayData.counterMax;  // the linear read reached data[last] too
        const float xm1 = (float)data[(i > 0) ? (i - 1) : 0];
        const float x1 = (float)data[i + 1];
        const float x2 = (float)data[((i + 2) <= lastI) ? (i + 2) : lastI];
        out_[n] = hermite4(xm1, (float)data[i], x1, x2, fr) * NORMALIZE_FACTOR_16BIT * metroPlayData.volumeMultiplier;
        pos += rate;
    }
    for (; n < kN; n++) out_[n] = 0.0f;
    metroPlayData.position = pos;
    if (pos >= last) {
        metroPlayData.position = 0.0f;
        metroPlayData.counter = 0;
        metroPlayData.active = false;
    }
    // the retriggered click's old one fades out over 32 samples (one block)
    if (metroPlayData.tailActive) {
        constexpr uint8_t kMetroSamples = sizeof(kMetronomeDataLibrary) / sizeof(kMetronomeDataLibrary[0]);
        const uint32_t lastIdx = metroPlayData.counterMax;
        const int16_t* td = kMetronomeDataLibrary[(metroPlayData.tailSample < kMetroSamples) ? metroPlayData.tailSample : 0][metroPlayData.tailBar ? 1 : 0];
        float tp = metroPlayData.tailPos;
        float tg = metroPlayData.tailGain;
        for (uint16_t k = 0; k < kN; k++) {
            if (tp >= last) break;
            const uint32_t i = (uint32_t)tp;
            const float fr = tp - (float)i;
            const float y = (float)td[i] + (fr * (float)(td[(i + 1) <= lastIdx ? (i + 1) : lastIdx] - td[i]));
            tg -= (1.0f / (float)kN);
            out_[k] += y * NORMALIZE_FACTOR_16BIT * metroPlayData.tailVol * maxf(tg, 0.0f);
            tp += rate;
        }
        metroPlayData.tailActive = false;
    }
    return true;
}

DSP_ITCM bool Controller::audio_sampleVoice(uint8_t layerNum_, float* out_) {
    /// @brief One sample layer: retrigger fade, HUMANIZE delay, pitch / direction read from SDRAM,
    /// ATTACK / DECAY envelope over START - END. Returns false when the layer is silent this block.

    const float kScale24 = 16777215.0f;
    const float kInvScale24 = 1.0f / 16777215.0f;
    LayerPlayData& lD = layerPlayData[layerNum_];
    BeatPlayData& aBD = lD.activeBeatPlayData;

    // 1. RETRIGGER: the running hit has faded out, the waiting one starts
    if (aBD.newBeatFlag) {
        // (a running hit still in its HUMANIZE delay has not sounded yet: the new one takes over at once instead of
        // waiting out that delay and playing a fade fragment of the old one; 2026-11-27)
        if ((aBD.counterFade >= 49) || !aBD.active || (aBD.delaySamples > 0)) {
            aBD.newBeatFlag = false;
            lD.beatStartFlag = true;
            lD.beatEndFlag = false;
            memcpy(&aBD, &lD.tempBeatPlayData, sizeof(BeatPlayData));
            memset(&lD.tempBeatPlayData, 0x00, sizeof(BeatPlayData));
            if (!aBD.active) {
                io.midi.txTriggerNoteOff[layerNum_] = true;
                return false;
            }
        }
    }
    if (!aBD.active) return false;

    // 2. HUMANIZE: silence before the hit
    uint16_t first = 0;
    if (aBD.delaySamples > 0) {
        if (aBD.delaySamples >= kN) {
            aBD.delaySamples -= kN;
            return false;
        }
        first = (uint16_t)aBD.delaySamples;
        aBD.delaySamples = 0;
        for (uint16_t n = 0; n < first; n++) out_[n] = 0.0f;
    }
    float* o = out_ + first;
    const uint16_t count = (uint16_t)(kN - first);
    const bool envOn = (aBD.envAttackInv > 0.0f) || (aBD.envDecayLen > 0.0f);

    // CONTINUOUS LFO: LEVEL (x^3 as the table, ramped, 5 ms) and PITCH (per block) follow their LFOs
    const Layer& layer = layerLibrary[layerNum_];
    const float lv = clampf(((float)layer.level + (50.0f * lfo_value(layer.lfoLevel, aBD.jitter))) * 0.01f, 0.0f, 1.0f);
    Smooth& lvl = g.layerLevel[layerNum_];
    const float lvlTarget = aBD.volumeMultiplier * lv * lv * lv;
    if (aBD.fresh) {
        lvl.reset(lvlTarget);
        aBD.fresh = false;
    }
    const float dVol = lvl.step(lvlTarget, blockCoef(5.0f));
    float vol = lvl.cur;
    if (lfoLive(layer.lfoPitch)) {
        const float pi = clampf((float)aBD.pitchHit + (100.0f * lfo_value(layer.lfoPitch, aBD.jitter)), 0.0f, (float)kMaxLayerPitch);
        aBD.increment = minf((0.5f + (0.01f * pi)) * aBD.tune * aBD.rate, 2.0f);  // kLayerPitchDataLibrary (no index steps) x TUNE x the sector rate, x 2 at most
        if (!aBD.fadeAction) aBD.setFadeStart();  // the end fade keeps its 50 output samples at the new pitch
    }
    constexpr float kStartFadeStep = 1.0f / 64.0f;  // START FADE: 64 samples (1.5 ms)
    const bool crush = (aBD.resolutionCoef != 0x00FFFFFF) && (aBD.resolutionCoef != 0);

    // ATTACK / DECAY gain at the current output position
    auto envGain = [&aBD]() -> float {
        float e = 1.0f;
        if (aBD.envAttackInv > 0.0f) e = minf(aBD.envPos * aBD.envAttackInv, 1.0f);
        if (aBD.envDecayLen > 0.0f) {
            const float rem = aBD.envTotal - aBD.envPos;
            if (rem < aBD.envDecayLen) e *= maxf(rem * aBD.envDecayInv, 0.0f);
        }
        aBD.envPos += aBD.increment;  // frames: the envelope keeps its place in the sample whatever the pitch
        return e;
    };
    auto crushSample = [&](float v_) -> float {
        uint32_t q = (uint32_t)(((v_ + 1.0f) * 0.5f) * kScale24);
        q &= aBD.resolutionCoef;
        return (((float)q * kInvScale24) * 2.0f) - 1.0f;
    };

    // a PITCH LFO can land on x 1.00 with a fractional position: that one keeps the interpolated path
    const bool fastPath = (aBD.increment == 1.0f) && (aBD.directionMode == 0) && (aBD.counter == (double)(uint32_t)aBD.counter);
    if (fastPath) {
        // 3a. UNITY PITCH FORWARD: one block read
        const uint32_t remainder = (uint32_t)(aBD.counterEnd - aBD.counter);
        const uint16_t copySize = (remainder > count) ? count : (uint16_t)remainder;
        float cache[kN];
        if (copySize > 0) sampleReadBlock(aBD.ramAddress, (uint32_t)aBD.counter, cache, copySize);
        if (aBD.counter == aBD.counterStart) midi_audioNoteOn(layerNum_, aBD.midiPitchPlusOne);
        uint16_t done = copySize;
        bool faded = false;  // an outside fade (source switch, sector reload: newBeatFlag false) is over: the hit ends
        for (uint16_t j = 0; j < copySize; j++) {
            float s = crush ? crushSample(cache[j]) : cache[j];
            if (aBD.startFade < 1.0f) {
                s *= aBD.startFade;
                aBD.startFade = minf(aBD.startFade + kStartFadeStep, 1.0f);
            }
            if (aBD.newBeatFlag && !aBD.fadeAction) aBD.fadeAction = true;
            if (!aBD.fadeAction && aBD.fadeFlag && ((aBD.counter + j) >= aBD.counterFadeStart)) aBD.fadeAction = true;
            if (aBD.fadeAction) {
                s *= kFadeVolumeMultiplier[aBD.counterFade];
                if (aBD.counterFade < 49) {
                    aBD.counterFade = (aBD.counterFade + aBD.fadeStepOf() < 49) ? (aBD.counterFade + aBD.fadeStepOf()) : 49;
                } else if (!aBD.newBeatFlag) {
                    faded = true;  // as the interpolated path (endFlag): it kept reading silence up to END (live sends, late note-off)
                }
            }
            if (envOn) s *= envGain();
            o[j] = s * vol;
            vol += dVol;
            if (faded) {
                done = (uint16_t)(j + 1);
                break;
            }
        }
        for (uint16_t j = done; j < count; j++) o[j] = 0.0f;
        aBD.counter += (double)done;
        if (faded || (done < count)) {
            lD.beatStartFlag = false;
            lD.beatEndFlag = true;
            aBD.active = false;
            aBD.counter = 0.0f;
            io.midi.txTriggerNoteOff[layerNum_] = true;
        }
        return true;
    }

    // 3b. PITCH / DIRECTION: Hermite-interpolated reads (4 points) from a window refilled with block reads; above x 1.00
    // the band-limited windowed-sinc read (kSincZ zero crossings at the new Nyquist, 2026-11-27)
    const bool bandLimited = (aBD.increment > 1.0f);
    const float sincStep = bandLimited ? ((kSincCut / aBD.increment) * (float)kSincRes) : 0.0f;  // table units per input sample
    const int32_t span = bandLimited ? (int32_t)ceilf(((float)kSincZ * aBD.increment) / kSincCut) : 2;  // samples each side
    static_assert(kSampleBlockMax >= (2 * I2S_BLOCK_SIZE) + (2 * 13) + 2, "window must cover a block at pitch 2.0 plus the sinc span");
    // highest index the reads may reach (counterEnd - 1 + 1), never past the sample's last frame (END 100: counterEnd is
    // counterMax, one past the data)
    const int32_t lastIdx = (int32_t)((aBD.counterEnd < aBD.counterMax) ? aBD.counterEnd : ((aBD.counterMax > 0) ? (aBD.counterMax - 1) : 0));
    float window[kSampleBlockMax];
    int32_t winStart = 0;
    int32_t winEnd = 0;
    uint16_t k = 0;
    for (; k < count; k++) {
        bool endFlag = false;
        const double counterPos = aBD.counter;
        const uint32_t counterInt = (uint32_t)counterPos;
        const float counterDiff = (float)(counterPos - (double)counterInt);

        // the window must hold [lo_, hi_]; it is refilled ahead in the direction of play
        auto ensure = [&](int32_t lo_, int32_t hi_) {
            if ((lo_ >= winStart) && (hi_ < winEnd)) return;
            const bool backward = (aBD.directionMode == 1) || ((aBD.directionMode == 2) && (aBD.directionPhase == 1)) || ((aBD.directionMode == 3) && (aBD.directionPhase == 0));
            uint32_t need = (uint32_t)((float)(count - k) * aBD.increment) + (uint32_t)(2 * span) + 2;
            if (need > kSampleBlockMax) need = kSampleBlockMax;
            int32_t start = backward ? (hi_ + 1 - (int32_t)need) : lo_;
            if (start < 0) start = 0;
            winStart = start;
            winEnd = start + (int32_t)need;
            sampleReadBlock(aBD.ramAddress, (uint32_t)winStart, window, (uint16_t)need);
            // RESOLUTION once per read, not once per tap (crushSample is per value: same result)
            if (crush) {
                for (uint32_t n = 0; n < need; n++) window[n] = crushSample(window[n]);
            }
        };
        auto at = [&](int32_t index_) -> float { return window[index_ - winStart]; };

        float s;
        const int32_t i0 = (int32_t)counterInt;
        if (bandLimited) {
            // taps i0 - span + 1 .. i0 + span, the edges held at the first / last frame; weights normalised (DC gain 1
            // whatever the fraction)
            const int32_t jLo = i0 - span + 1;
            const int32_t jHi = i0 + span;
            const int32_t lo = (jLo > 0) ? jLo : 0;
            const int32_t hi = (jHi < lastIdx) ? jHi : lastIdx;
            ensure(lo, (hi >= lo) ? hi : lo);
            float t = -(float)(counterPos - (double)jLo) * sincStep;
            float acc = 0.0f;
            float ws = 0.0f;
            // |t| is held at kSincLen, where the table is 0 (sinc[kSincLen], [kSincLen + 1]): such a tap weighs 0, no
            // branch. Inside the sample (nearly always) the taps run straight through the window, no edge clamps.
            if ((jLo >= lo) && (jHi <= hi)) {
                const float* wp = &window[jLo - winStart];
                for (int32_t j = jLo; j <= jHi; j++, t += sincStep) {
                    const float a = minf(fabsf(t), (float)kSincLen);
                    const int32_t ti = (int32_t)a;
                    const float w = g.sinc[ti] + ((a - (float)ti) * (g.sinc[ti + 1] - g.sinc[ti]));
                    acc += *wp++ * w;
                    ws += w;
                }
            } else {
                for (int32_t j = jLo; j <= jHi; j++, t += sincStep) {
                    const float a = minf(fabsf(t), (float)kSincLen);
                    const int32_t ti = (int32_t)a;
                    const float w = g.sinc[ti] + ((a - (float)ti) * (g.sinc[ti + 1] - g.sinc[ti]));
                    const int32_t jj = (j < lo) ? lo : ((j > hi) ? hi : j);
                    acc += at(jj) * w;
                    ws += w;
                }
            }
            s = (ws > 1.0e-6f) ? (acc / ws) : 0.0f;
        } else if (counterDiff == 0.0f) {
            ensure(i0, i0);
            s = at(i0);
        } else {
            const int32_t im1 = (i0 > 0) ? (i0 - 1) : 0;
            const int32_t i1 = ((i0 + 1) <= lastIdx) ? (i0 + 1) : lastIdx;
            const int32_t i2 = ((i0 + 2) <= lastIdx) ? (i0 + 2) : lastIdx;
            ensure(im1, i2);
            s = hermite4(at(im1), at(i0), at(i1), at(i2), counterDiff);
        }

        if (aBD.newBeatFlag && !aBD.fadeAction) aBD.fadeAction = true;
        if (!aBD.fadeAction) {
            // the end fade looks the way the sample moves now (PONG ends forwards, PING backwards)
            const bool forward = (aBD.directionMode == 0) || ((aBD.directionMode == 3) && (aBD.directionPhase == 1));
            const bool fadeTrigger = aBD.fadeFlag && (forward ? (aBD.counter >= aBD.counterFadeStart) : (aBD.counter <= aBD.counterFadeStart));
            if (fadeTrigger) aBD.fadeAction = true;
        }
        if (aBD.fadeAction) {
            s *= kFadeVolumeMultiplier[aBD.counterFade];
            if (aBD.counterFade < 49) {
                aBD.counterFade = (aBD.counterFade + aBD.fadeStepOf() < 49) ? (aBD.counterFade + aBD.fadeStepOf()) : 49;
            } else if (!aBD.newBeatFlag) {
                endFlag = true;
            }
        }
        if (aBD.startFade < 1.0f) {
            s *= aBD.startFade;
            aBD.startFade = minf(aBD.startFade + kStartFadeStep, 1.0f);
        }
        if (envOn) s *= envGain();
        o[k] = s * vol;
        vol += dVol;

        switch (aBD.directionMode) {
            case 0:  // forward
                if (aBD.counter == aBD.counterStart) midi_audioNoteOn(layerNum_, aBD.midiPitchPlusOne);
                aBD.counter += aBD.increment;
                if (aBD.counter > (aBD.counterEnd - 1.0f)) endFlag = true;
                break;
            case 1:  // backward
                if (aBD.counter == aBD.counterEnd - 1.0f) midi_audioNoteOn(layerNum_, aBD.midiPitchPlusOne);
                aBD.counter -= aBD.increment;
                if (aBD.counter < aBD.counterStart) endFlag = true;
                break;
            case 2:  // PING: forward, then backward
                if (aBD.directionPhase == 0) {
                    if (aBD.counter == aBD.counterStart) midi_audioNoteOn(layerNum_, aBD.midiPitchPlusOne);
                    aBD.counter += aBD.increment;
                    if (aBD.counter > (aBD.counterEnd - 1.0f)) {
                        aBD.counter = (double)aBD.counterEnd - 1.0;
                        aBD.directionPhase = 1;
                        aBD.fadeFlag = true;
                    }
                } else {
                    aBD.counter -= aBD.increment;
                    if (aBD.counter < aBD.counterStart) endFlag = true;
                }
                break;
            case 3:  // PONG: backward, then forward
                if (aBD.directionPhase == 0) {
                    if (aBD.counter == aBD.counterEnd - 1.0f) midi_audioNoteOn(layerNum_, aBD.midiPitchPlusOne);
                    aBD.counter -= aBD.increment;
                    if (aBD.counter < aBD.counterStart) {
                        aBD.counter = aBD.counterStart;
                        aBD.directionPhase = 1;
                        aBD.fadeFlag = true;
                    }
                } else {
                    aBD.counter += aBD.increment;
                    if (aBD.counter > (aBD.counterEnd - 1.0f)) endFlag = true;
                }
                break;
        }

        if (endFlag) {
            lD.beatStartFlag = false;
            lD.beatEndFlag = true;
            aBD.active = false;
            aBD.counter = 0.0f;
            io.midi.txTriggerNoteOff[layerNum_] = true;
            k++;
            break;
        }
    }
    for (; k < count; k++) o[k] = 0.0f;
    return true;
}

// synth DRIVE at 2 Fs: up, the blend of tanh and the dry sample at both points, down (the dry part goes through the same
// half-band, so a light DRIVE does not comb against it)
ALWAYSINLINE float synthDriveOs(SynthVoice& v_, float y_, float mix_) {
    float u0, u1;
    os2Up(v_.os, y_, u0, u1);
    u0 += mix_ * (driveShape(u0, v_.driveG, v_.driveInv) - u0);
    u1 += mix_ * (driveShape(u1, v_.driveG, v_.driveInv) - u1);
    return os2Down(v_.os, u0, u1);
}

DSP_ITCM bool Controller::audio_synthVoice(uint8_t voiceNum_, float* out_) {
    /// @brief Synth voice of a SYNTH layer (voiceNum_ = the layer): one mono voice, 10 engines (the panel's drawing
    /// models as sound), AD envelope, GATE, SLIDE and ARP. A new note request is taken at the block start.

    SynthVoice& v = g.synth[voiceNum_];
    const uint8_t layerNum = voiceNum_;
    LayerPlayData& lD = layerPlayData[layerNum];

    const Layer& layer = layerLibrary[layerNum];

    // 1. NOTE REQUEST
    // A voice that still sounds is first faded out in ~1 ms (the engine, its parameters and the level are
    // replaced at once, which would click); the request waits for it. SLIDE goes on without a new attack.
    bool take = false;
    SynthNote nt;
    if (synthNotePending[voiceNum_] && !layerAudible(layerNum)) {
        synthNotePending[voiceNum_] = false;  // MUTE / SOLO came after the request: the note is dropped (it blipped in)
    }
    if (synthNotePending[voiceNum_]) {
        const uint32_t primask = __get_PRIMASK();
        __disable_irq();
        memcpy(&nt, &synthNote[voiceNum_], sizeof(SynthNote));
        __set_PRIMASK(primask);
        const bool legato = v.active && v.slideOut && (v.stage != ENV_OFF) && (v.stage != ENV_RELEASE) && (nt.engine == v.engine);
        const bool sounding = v.active && (v.stage != ENV_OFF) && (v.env > 1.0e-3f);
        if (legato || !sounding) {
            __disable_irq();
            memcpy(&nt, &synthNote[voiceNum_], sizeof(SynthNote));  // the latest one
            synthNotePending[voiceNum_] = false;
            __set_PRIMASK(primask);
            take = true;
        } else if (!v.declick) {
            v.declick = true;
            v.stage = ENV_RELEASE;
            v.relMul = decayMul(1.0f);  // ~1 ms like a sample retrigger (2 ms made every overlapping note ~2 ms late)
            v.gateLeft = 0;
            v.arpCount = 1;
        }
    }
    if (take) {
        const bool legato = v.active && v.slideOut && (v.stage != ENV_OFF) && (v.stage != ENV_RELEASE) && (nt.engine == v.engine);
        v.declick = false;
        v.engine = (nt.engine < kSynthEngineTotal) ? nt.engine : 0;
        v.melodic = (v.engine >= kSynthEngineCount);
        for (uint8_t k = 0; k < 4; k++) {
            v.p[k] = nt.p[k];
            v.pAdd[k] = nt.pAdd[k];
        }
        v.level = nt.level * kSynthLevelCoef;
        v.jitter = nt.jitter;
        v.baseLog = nt.noteLog2Hz;
        v.attackSamples = nt.attackMs * 0.001f * kFs;
        if (v.melodic && (v.attackSamples < 22.0f)) v.attackSamples = 22.0f;  // 0.5 ms: no click on a melodic start
        v.decaySamples = maxf(nt.decayMs * 0.001f * kFs, 16.0f);
        v.decMul = expf(-4.6f / v.decaySamples);
        v.decDu = 1.0f / v.decaySamples;
        v.relMul = decayMul(6.0f);
        v.slideOut = nt.slide;
        v.arpCount = (nt.arpCount >= 1 && nt.arpCount <= 8) ? nt.arpCount : 1;
        for (uint8_t k = 0; k < 8; k++) v.arpSemis[k] = nt.arpSemis[k];
        v.stepLen = nt.stepSamples;
        v.stepGate = nt.gateSamples;
        v.arpStep = 0;
        v.stepLeft = v.stepLen;

        // engine constants of this note
        const float A = v.p[0], B = v.p[1], C = v.p[2], D = v.p[3];
        switch (v.engine) {
            case 0:  // KICK
            case 2:  // TOM
                v.sweepMul = expf(-1.0f / ((0.002f + (B * 0.1f)) * kFs));
                v.sweepDepth = 8.0f * A;
                v.clickMul = expf(-1.0f / (0.002f * kFs));
                v.nCoef = onePoleCoef(2500.0f);
                v.driveG = 1.0f + (6.0f * D);
                break;
            case 1:  // SNARE
                v.sweepMul = expf(-1.0f / (0.01f * kFs));
                v.sweepDepth = 4.0f * D;
                v.nCoef = onePoleCoef(1500.0f + (14000.0f * C * C));
                v.nHp = onePoleCoef(300.0f);
                v.driveG = 1.0f;
                break;
            case 3:  // HAT
                biquadDesign(v.nc, BQ_HP, 2000.0f + (6000.0f * B), 0.707f);
                v.driveG = 1.0f + (6.0f * D);
                break;
            case 4:  // CLAP
                v.gap = (uint32_t)((4.0f + (20.0f * A)) * 0.001f * kFs);
                v.burstMul = expf(-1.0f / (0.003f * kFs));
                v.tail = C;
                biquadDesign(v.nc, BQ_BP, 800.0f + (2200.0f * B), 1.2f);
                v.driveG = 1.0f + (6.0f * D);
                break;
            case 5:  // ANALOG
                v.detune = exp2f(D / 1200.0f);
                break;
            case 9:  // PLUCK
                v.lDamp = 0.05f + (0.55f * A);
                v.lLoss = 0.9995f - (0.012f * A);
                break;
            default:
                break;
        }
        v.driveInv = 1.0f / tanhFast(maxf(v.driveG, 1.0f));
        v.driveMix = minf(D * 10.0f, 1.0f);  // DRIVE 0 .. 10 % blends in (no level step)
        {
            // DRIVE at 2 Fs (2026-11-27) on KICK / TOM / HAT / CLAP when this note has a DRIVE; the path is fixed for the note
            // (the half-band delay switched in or out inside it would click); a path that was off starts from silence
            const bool useOs = (v.driveMix > 0.0f) && ((v.engine == 0) || (v.engine == 2) || (v.engine == 3) || (v.engine == 4));
            if (useOs && !v.driveOs) v.os.clear();
            v.driveOs = useOs;
        }

        v.active = true;
        v.holdSamples = nt.holdSamples;
        synthStartNote(v, v.arpSemis[0], (v.arpCount > 1) ? v.stepGate : ((v.slideOut) ? 0 : v.stepGate), legato, (v.arpCount == 1) && v.slideOut);
        if (!legato) {
            // the level and the pitch start where this note is, not where the last one was
            const float lv0 = clampf(((float)layer.level + (50.0f * lfo_value(layer.lfoLevel, v.jitter))) * 0.01f, 0.0f, 1.0f);
            v.lvl.reset(v.level * lv0 * lv0 * lv0);
            v.hzOut = v.hz * exp2f(24.0f * lfo_value(layer.lfoSynthPitch, v.jitter) * (1.0f / 12.0f));
        }
        if (!legato) {
            lD.beatStartFlag = true;
            lD.beatEndFlag = false;
            midi_audioNoteOn(layerNum, nt.midiPitchPlusOne);
        }
    }

    if (!v.active) return false;

    // 2. CONTINUOUS LFO (read once per block, ramped inside it)
    // LEVEL x its LFO (5 ms)
    const float lv = clampf(((float)layer.level + (50.0f * lfo_value(layer.lfoLevel, v.jitter))) * 0.01f, 0.0f, 1.0f);
    const float dLvl = v.lvl.step(v.level * lv * lv * lv, blockCoef(5.0f));
    float lvl = v.lvl.cur;

    // continuous A-D (kSynthContinuousMask): the knob now plus its LFO, ACCENT boost kept
    float dP[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float P[4] = {v.p[0], v.p[1], v.p[2], v.p[3]};
    const uint8_t mask = kSynthContinuousMask[(v.engine < kSynthEngineTotal) ? v.engine : 0];
    if (mask != 0) {
        for (uint8_t k = 0; k < 4; k++) {
            if (!(mask & (1U << k))) continue;
            const SynthParamDef& def = kSynthEngineLibrary[v.engine].param[k];
            const float raw = clampf((float)layer.synthParam[v.engine][k] + ((float)def.max * lfo_value(layer.lfoSynth[v.engine][k], v.jitter)), 0.0f, (float)def.max);
            float val;
            switch (def.type) {
                case SPT_BIPCT: val = (raw - 50.0f) * 0.01f; break;
                case SPT_CENT: val = raw; break;
                default: val = clampf((raw * 0.01f) + v.pAdd[k], 0.0f, 1.0f); break;
            }
            dP[k] = (val - v.p[k]) * kInvN;
            v.p[k] = val;
        }
        if (v.engine == 5) v.detune = exp2f(v.p[3] * (1.0f / 1200.0f));  // ANALOG DETUNE
        if (v.engine == 9) {                                            // PLUCK DAMPING
            v.lDamp = 0.05f + (0.55f * v.p[0]);
            v.lLoss = 0.9995f - (0.012f * v.p[0]);
        }
    }

    // PITCH: SLIDE glide per block, then its LFO (+-24 semitones x DEPTH); linear inside the block
    if (v.glideK > 0.0f) {
        v.logHz += v.glideK * (v.logTarget - v.logHz);
        if (fabsf(v.logTarget - v.logHz) < 1.0e-4f) {
            v.logHz = v.logTarget;
            v.glideK = 0.0f;
        }
        v.hz = pow2(v.logHz);
    }
    const float lfoRatio = lfoLive(layer.lfoSynthPitch) ? exp2f(24.0f * lfo_value(layer.lfoSynthPitch, v.jitter) * (1.0f / 12.0f)) : 1.0f;
    float hz = v.hzOut;
    float dHz = ((v.hz * lfoRatio) - hz) * kInvN;

    // MUTE (or another layer's SOLO) while a note rings: its arpeggio stops and the note is released now. The ARP plays
    // its steps inside the voice, so muting only stopped new beats and the arpeggio ran on (2026-11-27, user decision).
    if (!layerAudible(layerNum) && v.active) {
        v.arpCount = 1;
        v.gateLeft = 0;
        if ((v.stage != ENV_OFF) && (v.stage != ENV_RELEASE)) v.stage = ENV_RELEASE;
    }

    float A = P[0], B = P[1], C = P[2], D = P[3];
    for (uint16_t n = 0; n < kN; n++) {
        // ARP: next note of the beat
        if (v.arpCount > 1) {
            if (v.stepLeft > 0) v.stepLeft--;
            if ((v.stepLeft == 0) && ((uint8_t)(v.arpStep + 1) < v.arpCount)) {
                v.arpStep++;
                v.stepLeft = v.stepLen;
                // every step reads the LFOs that are taken at a hit (2026-11-27, user decision: a sample / drum fill
                // step is a hit of its own and read them already): ATTACK, DECAY and the stepped A-D (those outside
                // kSynthContinuousMask, which move every block anyway); only assigned, active LFOs change anything
                if (lfoLive(layer.lfoSynthAttack)) {
                    const int16_t att = (int16_t)clamp((int16_t)(layer.synthAttack + (int16_t)roundf((float)kSynthMaxAttack * lfo_value(layer.lfoSynthAttack, v.jitter))), (int16_t)0, (int16_t)kSynthMaxAttack);
                    v.attackSamples = maxf((float)kSynthTimeMs[att] * 0.001f * kFs, 22.0f);  // melodic: 0.5 ms at least
                }
                if (lfoLive(layer.lfoSynthDecay)) {
                    const int16_t dec = (int16_t)clamp((int16_t)(layer.synthDecay + (int16_t)roundf((float)kSynthMaxDecay * lfo_value(layer.lfoSynthDecay, v.jitter))), (int16_t)kSynthMinDecay, (int16_t)kSynthMaxDecay);
                    v.decaySamples = maxf((float)kSynthTimeMs[dec] * 0.001f * kFs, 16.0f);
                    v.decMul = expf(-4.6f / v.decaySamples);
                    v.decDu = 1.0f / v.decaySamples;
                }
                for (uint8_t k = 0; k < 4; k++) {
                    if (mask & (1U << k)) continue;
                    if (!lfoLive(layer.lfoSynth[v.engine][k])) continue;
                    const SynthParamDef& def = kSynthEngineLibrary[v.engine].param[k];
                    const int16_t pv = (int16_t)clampf(roundf((float)layer.synthParam[v.engine][k] + ((float)def.max * lfo_value(layer.lfoSynth[v.engine][k], v.jitter))), 0.0f, (float)def.max);
                    float val;
                    switch (def.type) {
                        case SPT_BIPCT: val = ((float)pv - 50.0f) * 0.01f; break;
                        case SPT_WAVE:
                        case SPT_CENT: val = (float)pv; break;
                        case SPT_RATIO: val = 0.5f + (0.25f * (float)pv); break;
                        default: val = clampf(((float)pv * 0.01f) + v.pAdd[k], 0.0f, 1.0f); break;  // ACCENT boost kept
                    }
                    v.p[k] = val;
                    P[k] = val;
                    dP[k] = 0.0f;
                    if (k == 0) A = val;  // the engine reads the locals: the new value from this step on (not the next block)
                    else if (k == 1) B = val;
                    else if (k == 2) C = val;
                    else D = val;
                }
                const bool last = ((uint8_t)(v.arpStep + 1) >= v.arpCount);
                synthStartNote(v, v.arpSemis[v.arpStep], (last && v.slideOut) ? 0 : v.stepGate, false, last && v.slideOut);
                hz = v.hz * lfoRatio;
                dHz = 0.0f;
            }
        }

        // GATE: release when the note ends
        if (v.gateLeft > 0) {
            if (--v.gateLeft == 0) v.stage = ENV_RELEASE;
        }

        // ENVELOPE
        switch (v.stage) {
            case ENV_ATTACK:
                v.env += v.attInc;
                if (v.env >= 1.0f) {
                    v.env = 1.0f;
                    v.stage = v.holdOn ? ENV_HOLD : ENV_DECAY;
                }
                break;
            case ENV_HOLD:
                // SLIDE: full level until the next note glides in (or the timeout: no next note came)
                if ((v.holdLeft > 0) && (--v.holdLeft == 0)) v.stage = ENV_RELEASE;
                break;
            case ENV_DECAY:
                v.decExp *= v.decMul;
                v.decU += v.decDu;
                if (v.decU >= 1.0f) {
                    v.env = 0.0f;
                    v.stage = ENV_OFF;
                } else {
                    v.env = v.decPeak * v.decExp * (1.0f - (v.decU * v.decU * v.decU));
                }
                break;
            case ENV_RELEASE:
                v.env *= v.relMul;
                if (v.env < 1.0e-4f) {
                    v.env = 0.0f;
                    v.stage = ENV_OFF;
                }
                break;
            default:
                break;
        }
        const float env = v.env;

        // ENGINE
        const float dt = hz * kInvFs;
        float y = 0.0f;
        switch (v.engine) {
            case 0:    // KICK: sine with a pitch sweep from PITCH / 4, CLICK, DRIVE
            case 2: {  // TOM: from PITCH / 2, NOISE instead of CLICK
                const float f0 = hz * ((v.engine == 0) ? 0.25f : 0.5f);
                v.ph[0] = wrap01(v.ph[0] + (f0 * (1.0f + (v.sweepDepth * v.sweep)) * kInvFs));
                v.sweep *= v.sweepMul;
                y = sin01(v.ph[0]);
                if (v.engine == 0) {
                    y += C * v.rng.next() * v.click;
                    v.click *= v.clickMul;
                } else {
                    v.n1 += v.nCoef * (v.rng.next() - v.n1);
                    y = (y * (1.0f - (0.5f * C))) + (C * 1.5f * v.n1);
                }
                if (v.driveOs) y = synthDriveOs(v, y, (D > 0.0f) ? v.driveMix : 0.0f);
            } break;
            case 1: {  // SNARE: body at PITCH x 3/4 (SWEEP), noise (SNAP, COLOR), TONE balance
                const float f0 = hz * 0.75f;
                v.ph[0] = wrap01(v.ph[0] + (f0 * (1.0f + (v.sweepDepth * v.sweep)) * kInvFs));
                v.sweep *= v.sweepMul;
                const float body = sin01(v.ph[0]);
                v.n1 += v.nCoef * (v.rng.next() - v.n1);
                v.n2 += v.nHp * (v.n1 - v.n2);
                const float noise = (v.n1 - v.n2) * 1.6f;
                y = (A * body) + ((1.0f - A) * (0.3f + (0.7f * B)) * noise);
            } break;
            case 3: {  // HAT: 6 square waves (METAL) / noise, COLOR high-pass, RESONANCE tone, DRIVE
                static const float kRatio[6] = {2.0f, 3.0f, 4.16f, 5.43f, 6.79f, 8.21f};
                float m = 0.0f;
                for (uint8_t k = 0; k < 6; k++) {
                    v.ph[k] = wrap01(v.ph[k] + (dt * kRatio[k]));
                    m += (v.ph[k] < 0.5f) ? 1.0f : -1.0f;
                }
                m *= (1.0f / 6.0f);
                y = (A * m) + ((1.0f - A) * v.rng.next());
                v.ph[6] = wrap01(v.ph[6] + (dt * 8.0f));
                y = (y * (0.4f + (0.6f * B))) + (C * 0.5f * sin01(v.ph[6]));
                y = biquad(v.nc, v.ns, y) * 1.4f;
                if (v.driveOs) y = synthDriveOs(v, y, (D > 0.0f) ? v.driveMix : 0.0f);
            } break;
            case 4: {  // CLAP: 3 noise bursts SPREAD apart, then the TAIL; COLOR band-pass, DRIVE
                v.t++;
                if ((v.burstsLeft > 0) && (v.t >= v.nextBurst)) {
                    v.burst = 1.0f;
                    v.burstsLeft--;
                    v.nextBurst += v.gap;
                }
                const float amp = maxf(v.burst, (v.t >= (2 * v.gap)) ? v.tail : 0.0f);
                v.burst *= v.burstMul;
                y = biquad(v.nc, v.ns, v.rng.next()) * 2.5f * amp;
                if (v.driveOs) y = synthDriveOs(v, y, (D > 0.0f) ? v.driveMix : 0.0f);
            } break;
            case 5: {  // ANALOG: 2 oscillators (WAVE, DETUNE), SHAPE (pulse width / fold), SUB
                const uint8_t w = (A < 0.5f) ? 0 : ((A < 1.5f) ? 1 : ((A < 2.5f) ? 2 : 3));
                const float pw = 0.5f - (0.45f * B);
                const float dt2 = dt * v.detune;
                v.ph[0] = wrap01(v.ph[0] + dt);
                v.ph[1] = wrap01(v.ph[1] + dt2);
                v.ph[2] = wrap01(v.ph[2] + (0.5f * dt));
                float o = 0.5f * (wave(w, v.ph[0], dt, pw) + wave(w, v.ph[1], dt2, pw));
                if (w != 1) o = ((1.0f - B) * o) + (B * adaaFold(v.adFold, o * (1.0f + (3.0f * B))));
                y = ((1.0f - (0.5f * C)) * o) + (0.5f * C * squareBlep(v.ph[2], 0.5f * dt, 0.5f));
            } break;
            case 6: {  // FM: 2 operators, RATIO, INDEX (with INDEX ENV), FEEDBACK
                v.ph[1] = wrap01(v.ph[1] + (dt * A));
                const float mod = sin01(v.ph[1] + (C * 1.5f * v.fbPrev * (1.0f / kTwoPi)));
                v.fbPrev = mod;
                const float index = B * 5.0f * ((1.0f - D) + (D * env));
                v.ph[0] = wrap01(v.ph[0] + dt);
                y = sin01(v.ph[0] + (index * mod * (1.0f / kTwoPi)));
            } break;
            case 7: {  // AM / RING: carrier WAVE x modulator at RATIO, DEPTH, SUB
                const uint8_t w = (C < 0.5f) ? 0 : ((C < 1.5f) ? 1 : ((C < 2.5f) ? 2 : 3));
                v.ph[0] = wrap01(v.ph[0] + dt);
                v.ph[1] = wrap01(v.ph[1] + (dt * A));
                v.ph[2] = wrap01(v.ph[2] + (0.5f * dt));
                const float car = wave(w, v.ph[0], dt, 0.5f);
                y = car * ((1.0f - B) + (B * sin01(v.ph[1])));
                y = ((1.0f - (0.5f * D)) * y) + (0.5f * D * squareBlep(v.ph[2], 0.5f * dt, 0.5f));
            } break;
            case 8: {  // FOLD: sine folded by FOLD (with FOLD ENV), SYMMETRY offset, SUB
                v.ph[0] = wrap01(v.ph[0] + dt);
                v.ph[2] = wrap01(v.ph[2] + (0.5f * dt));
                const float gain = 1.0f + (6.0f * A * ((1.0f - D) + (D * env)));
                y = adaaFold(v.adFold, (sin01(v.ph[0]) + B) * gain);
                y = ((1.0f - (0.5f * C)) * y) + (0.5f * C * squareBlep(v.ph[2], 0.5f * dt, 0.5f));
            } break;
            case 9: {  // PLUCK: Karplus-Strong string (DAMPING), BODY sine, NOISE at the hit
                // the loop is the line plus the damping's delay (the two-tap average delays by lDamp samples): read
                // that much earlier, so the string is in tune with its BODY (it was up to 49 cents flat at C7, 2026-11-27)
                const float len = clampf((kFs / maxf(hz, 22.0f)) - v.lDamp, 2.0f, (float)(kPluckLine - 4));
                const float pos = (float)v.lw - len;
                const int32_t i = (int32_t)floorf(pos);
                const float fr = pos - (float)i;
                const float a = v.line[(uint32_t)i & kPluckMask];
                const float b = v.line[(uint32_t)(i + 1) & kPluckMask];
                const float s = a + (fr * (b - a));
                const float lp = s + (v.lDamp * (v.lPrev - s));
                v.lPrev = s;
                v.line[v.lw] = lp * v.lLoss;
                v.lw = (uint16_t)((v.lw + 1) & kPluckMask);
                v.ph[0] = wrap01(v.ph[0] + dt);
                y = ((1.0f - C) * s * 1.5f) + (C * sin01(v.ph[0]));
                y += D * v.rng.next() * v.lNoise;
                v.lNoise *= 0.9997f;
            } break;
            default:
                break;
        }

        // dc blocker (folds and offsets), envelope, level
        const float dc = y - v.dcX + (0.9985f * v.dcY);
        v.dcX = y;
        v.dcY = dc;
        out_[n] = dc * env * lvl;
        lvl += dLvl;
        hz += dHz;
        A += dP[0];
        B += dP[1];
        C += dP[2];
        D += dP[3];
    }
    v.hzOut = hz;

    // 3. END OF THE NOTE (an arpeggio waits for its next step even when a step has died out)
    const bool arpWaits = (v.arpCount > 1) && ((uint8_t)(v.arpStep + 1) < v.arpCount);
    if ((v.stage == ENV_OFF) && !arpWaits) {
        v.declick = false;
        v.active = false;
        v.env = 0.0f;
        lD.beatStartFlag = false;
        lD.beatEndFlag = true;
        io.midi.txTriggerNoteOff[layerNum] = true;
    }
    return true;
}

////////////////////////////////////////////////////////////////////////////////
/* Output Stage ---------------------------------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

DSP_ITCM void Controller::audio_output(const float* left_, const float* right_, uint32_t* outputBuffer_) {
    /// @brief PAN gains, output low-pass, LIMITER (ceiling -10 .. 0 dB, one block look-ahead, 80 ms release),
    /// peak meters, soft clip, 32-bit I2S words.

    // MUTE fades over 5 ms (7 blocks) both ways instead of cutting the waveform (2026-11-27)
    const float muteG0 = g.muteG;
    g.muteG = mixer.masterMute ? maxf(g.muteG - (1.0f / 7.0f), 0.0f) : minf(g.muteG + (1.0f / 7.0f), 1.0f);
    const float dMuteG = (g.muteG - muteG0) * kInvN;
    // the limiter plays one block late: the last faded block is still played once before the output goes to zero
    // (returning at once dropped it, a step from 1/7 to 0)
    if (mixer.masterMute && (muteG0 <= 0.0f) && g.muteHeld) {
        memset(outputBuffer_, 0, kN * I2S_CHANNEL_COUNT * sizeof(uint32_t));
        memset(g.limL, 0, sizeof(g.limL));  // unmuting starts from silence, not from a stale block
        memset(g.limR, 0, sizeof(g.limR));
        g.limPk = 0.0f;
        return;
    }
    g.muteHeld = mixer.masterMute && (muteG0 <= 0.0f);  // this block plays the last faded one and stores zeros
    // 1. PAN gains and the output low-pass on the incoming block
    float inL[kN], inR[kN];
    float pkIn = 0.0f;
    for (uint16_t i = 0; i < kN; i++) {
        const float mg = muteG0 + (dMuteG * (float)(i + 1));
        float l = left_[i] * mixer.volumeLeftFloat * mg;
        float r = right_[i] * mixer.volumeRightFloat * mg;
        for (uint8_t c = 0; c < kLpfLibrarySize; c++) {
            Lpf& f = lpf[c];
            if (!f.active) continue;
            float& x = (c == 0) ? l : r;
            const float y = (f.a0 * x) + (f.a1 * f.dataIn[1]) + (f.a2 * f.dataIn[2]) - (f.b1 * f.dataOut[1]) - (f.b2 * f.dataOut[2]);
            f.dataIn[2] = f.dataIn[1];
            f.dataIn[1] = x;
            f.dataOut[2] = f.dataOut[1];
            f.dataOut[1] = y;
            x = (y * f.wet) + (x * f.dry);
        }
        inL[i] = l;
        inR[i] = r;
        pkIn = maxf(pkIn, maxf(fabsf(l), fabsf(r)));
    }

    constexpr float kOutMax = 0.99999994f;  // largest float below 1
    // 2. LIMITER with one block of look-ahead: the block played now is the previous one (g.limL / limR). The gain
    // ramps down across it to what the incoming block needs, so a peak never meets a gain step (the old instant
    // attack distorted the front of the hits); the gain at the block start already suits this block (it was the
    // incoming one last time). Release 80 ms, never above what the incoming block allows.
    const float ceiling = powf(10.0f, ((float)mixer.limiter - 10.0f) * 0.05f);
    const float release = 1.0f - expf(-1.0f / (0.08f * kFs));
    const float need = (pkIn > ceiling) ? (ceiling / pkIn) : 1.0f;
    // the block played now must stay under the ceiling as well: its own limit, with the CURRENT ceiling (a LIMITER
    // knob move takes effect at once); the release never rises above either limit
    const float capPlay = (g.limPk > ceiling) ? (ceiling / g.limPk) : 1.0f;
    float gain = minf(g.limGain, capPlay);
    const float cap = minf(need, capPlay);
    const float dDown = (need < gain) ? ((need - gain) * kInvN) : 0.0f;
    for (uint16_t i = 0; i < kN; i++) {
        float l = g.limL[i];
        float r = g.limR[i];
        if (dDown < 0.0f) {
            gain += dDown;
        } else {
            gain += release * (cap - gain);
            if (gain > cap) gain = cap;
        }
        l *= gain;
        r *= gain;

        if (fabsf(l) > audioPeak_L) audioPeak_L = fabsf(l);
        if (fabsf(r) > audioPeak_R) audioPeak_R = fabsf(r);

        // safety limit only (2026-11-27, user decision): the limiter already keeps the played block under its ceiling
        // (<= 0 dBFS); the old soft knee from 0.667 (-3.5 dBFS) squeezed every peak above it (0 dBFS -> -0.32 dB, with
        // harmonics). Just under 1 so the 32-bit conversion never reaches 2^31.
        l = clampf(l, -kOutMax, kOutMax);
        r = clampf(r, -kOutMax, kOutMax);
        outputBuffer_[i * 2] = (uint32_t)(int32_t)(l * INT32_MAX_FLOAT);
        outputBuffer_[(i * 2) + 1] = (uint32_t)(int32_t)(r * INT32_MAX_FLOAT);
        g.limL[i] = inL[i];
        g.limR[i] = inR[i];
    }
    g.limGain = gain;
    g.limPk = pkIn;
}

////////////////////////////////////////////////////////////////////////////////
/* Note Requests (sequencer, pads, MIDI) -------------------------------------*/
////////////////////////////////////////////////////////////////////////////////

float Controller::lfo_offset(uint8_t lfoAssign_) {
    /// @brief Value of an assigned LFO at a hit, as an offset (value - 0.5) x DEPTH: the wave right now (RANDOM
    /// a new random value per hit, as before) and a new JITTER draw; 0 when none / off.

    if ((lfoAssign_ == 0) || (lfoAssign_ > kLfoLibrarySize)) return 0.0f;
    const Lfo& lfo = lfoLibrary[lfoAssign_ - 1];
    if (!lfo.active) return 0.0f;
    float v = lfo_wave(lfoAssign_ - 1, false);
    if (lfo.jitter > 0) v += ((((float)(rngRand() % 20001)) * 0.0001f) - 1.0f) * (float)lfo.jitter * 0.005f;
    return (v - 0.5f) * kNumberDataLibrary[lfo.depth].stdMultiplier;
}

DSP_ITCM float Controller::lfo_value(uint8_t lfoAssign_, float jitter_) {
    /// @brief Continuous read (audio path, once per block per target): the LFO wave smoothed over 25 ms
    /// (processAudioBlock), so SQUARE / SAW edges and RANDOM steps glide instead of switching; RANDOM is
    /// 8 held steps per cycle (as the panel). JITTER: jitter_ (-1..1, drawn once per hit) x JITTER / 2, a fixed
    /// offset on the wave. Offset (value - 0.5) x DEPTH; 0 when none / off. No rngRand() (audio interrupt).

    if ((lfoAssign_ == 0) || (lfoAssign_ > kLfoLibrarySize)) return 0.0f;
    const Lfo& lfo = lfoLibrary[lfoAssign_ - 1];
    if (!lfo.active) return 0.0f;
    float v = g.lfoSmInit[lfoAssign_ - 1] ? g.lfoSm[lfoAssign_ - 1] : lfo_wave(lfoAssign_ - 1, true);
    if (lfo.jitter > 0) v += jitter_ * (float)lfo.jitter * 0.005f;
    return (v - 0.5f) * kNumberDataLibrary[lfo.depth].stdMultiplier;
}

DSP_ITCM float Controller::lfo_scale(uint8_t lfoAssign_) {
    /// @brief Module LFO (FILTER / REVERB MIX, EFFECT REV / MIX): factor 1 - DEPTH x (1 - wave) of the smoothed
    /// wave, so the value moves between (1 - DEPTH) x value and value (MIX 100, DEPTH 100: 0 .. 100 following
    /// the wave; MIX 60, DEPTH 50: 30 .. 60). 1 when none / off. JITTER: the offset drawn at each cycle start
    /// (Lfo::cycleJitter, glided 60 ms) x JITTER / 2, as a hit's JITTER on the layers (2026-11-27).

    if ((lfoAssign_ == 0) || (lfoAssign_ > kLfoLibrarySize)) return 1.0f;
    const Lfo& lfo = lfoLibrary[lfoAssign_ - 1];
    if (!lfo.active) return 1.0f;
    float w = g.lfoSmInit[lfoAssign_ - 1] ? g.lfoSm[lfoAssign_ - 1] : lfo_wave(lfoAssign_ - 1, true);
    if ((lfo.jitter > 0) && g.lfoSmInit[lfoAssign_ - 1]) w += g.lfoJit[lfoAssign_ - 1] * (float)lfo.jitter * 0.005f;
    return 1.0f - (kNumberDataLibrary[lfo.depth].stdMultiplier * (1.0f - clampf(w, 0.0f, 1.0f)));
}

DSP_ITCM float Controller::lfo_wave(uint8_t lfoNum_, bool hold_) {
    /// @brief Wave 0..1 of an LFO at its position: SHAPE phase warp (50 neutral, as the panel), INVERT.
    /// The RANDOM table is white noise; hold_ reads it as 8 held steps per cycle (continuous reads).

    const Lfo& lfo = lfoLibrary[(lfoNum_ < kLfoLibrarySize) ? lfoNum_ : 0];
    float u = lfo.sampleCounter * (1.0f / kLfoSampleSize);
    u -= floorf(u);
    const float sk = clampf((float)lfo.shape * 0.01f, 0.02f, 0.98f);
    u = (u < sk) ? (0.5f * u / sk) : (0.5f + (0.5f * (u - sk) / (1.0f - sk)));
    int32_t k = (int32_t)(u * kLfoSampleSize);
    if (k < 0) k = 0;
    if (k >= (int32_t)kLfoSampleSize) k = (int32_t)kLfoSampleSize - 1;
    const uint8_t type = (lfo.type <= kMaxLfoType) ? lfo.type : 0;
    if (hold_ && (type == 4)) k = (int32_t)(((floorf(u * 8.0f) + 0.5f) * 0.125f) * kLfoSampleSize);  // RANDOM: 8 steps
    if (k >= (int32_t)kLfoSampleSize) k = (int32_t)kLfoSampleSize - 1;
    float v = kLfoDataLibrary[type][k];
    if (lfo.invert) v = 1.0f - v;
    return v;
}

void Controller::synth_trigger(uint8_t layerNum_, float fillVolMultiplier_, const Beat* beat_, uint16_t beatTicks_,
                               uint8_t midiPitchPlusOne_) {
    /// @brief SYNTH layer hit: reads the layer (LEVEL, PITCH, ATTACK, DECAY, A-D, sends with their LFOs) and,
    /// on a melodic beat, NOTE / GATE / SLIDE / ACCENT / ARP; publishes the note to the audio interrupt.

    if (!layerIsSynth(layerNum_)) return;
    const Layer& layer = layerLibrary[layerNum_];

    // PROB
    const int16_t prob = (int16_t)clamp((int16_t)(layer.probability + (int16_t)roundf(100.0f * lfo_offset(layer.lfoProbability))), (int16_t)0, (int16_t)100);
    if ((int)(rngRand() % 10000) >= (int)(kNumberDataLibrary[prob].stdMultiplier * 10000.0f)) return;  // PROB 0: never (">" let 1 in 10000 through)

    SynthNote nt;
    memset(&nt, 0, sizeof(nt));
    nt.midiPitchPlusOne = midiPitchPlusOne_;
    const uint8_t kind = (layer.synthKind < kSynthKindCount) ? layer.synthKind : 0;
    const uint8_t eng = (uint8_t)((kind * kSynthEngineCount) + ((layer.synthEngine[kind] < kSynthEngineCount) ? layer.synthEngine[kind] : 0));
    const bool melodic = (kind == SYNTH_MELODIC);
    nt.engine = eng;

    // A-D with their LFOs (discrete values step through the list)
    for (uint8_t k = 0; k < 4; k++) {
        const SynthParamDef& def = kSynthEngineLibrary[eng].param[k];
        const int16_t raw = (int16_t)layer.synthParam[eng][k] + (int16_t)roundf((float)def.max * lfo_offset(layer.lfoSynth[eng][k]));
        const uint8_t pv = (uint8_t)clamp(raw, (int16_t)0, (int16_t)def.max);
        switch (def.type) {
            case SPT_BIPCT: nt.p[k] = ((float)pv - 50.0f) * 0.01f; break;
            case SPT_WAVE:
            case SPT_CENT: nt.p[k] = (float)pv; break;
            case SPT_RATIO: nt.p[k] = 0.5f + (0.25f * (float)pv); break;
            default: nt.p[k] = (float)pv * 0.01f; break;
        }
    }

    // gain without LEVEL: LEVEL and its LFO are applied by the audio path every block (continuous LFO)
    nt.level = kLayerVolumeCoef * fillVolMultiplier_ * mixer.masterVolumeFloat;
    nt.jitter = ((float)(rngRand() % 20001) * 0.0001f) - 1.0f;

    // ATTACK / DECAY (ms lists) with their LFOs
    const int16_t att = (int16_t)clamp((int16_t)(layer.synthAttack + (int16_t)roundf((float)kSynthMaxAttack * lfo_offset(layer.lfoSynthAttack))), (int16_t)0, (int16_t)kSynthMaxAttack);
    const int16_t dec = (int16_t)clamp((int16_t)(layer.synthDecay + (int16_t)roundf((float)kSynthMaxDecay * lfo_offset(layer.lfoSynthDecay))), (int16_t)kSynthMinDecay, (int16_t)kSynthMaxDecay);
    nt.attackMs = (float)kSynthTimeMs[att];
    nt.decayMs = (float)kSynthTimeMs[dec];

    // NOTE: the beat's note on a melodic beat, else the layer PITCH (its LFO bends it in the audio path)
    uint8_t note = layer.synthPitch;
    if (melodic && (beat_ != nullptr)) note = beat_->getNote();
    // DRUM: the beat TUNE (SONG, -12 .. +12 semitones) on the layer PITCH
    const int8_t tune = (!melodic && (beat_ != nullptr)) ? beat_->tune : (int8_t)0;
    nt.noteLog2Hz = log2f(65.406f) + ((float)((int16_t)note + tune) * (1.0f / 12.0f));  // C2 = 65.4 Hz (as the panel)
    // (the sends and their LFOs are read live by the audio path)

    nt.arpCount = 1;
    nt.arpSemis[0] = 0;
    if (melodic && (beat_ != nullptr)) {
        // beat length in samples at the current tempo
        const float tempo = (rhythm.tempoFine > 1.0f) ? rhythm.tempoFine : (float)rhythm.tempo;
        const float samplesPerTick = (60.0f * (float)AUDIO_SAMPLE_RATE) / (tempo * (float)kMeasureInterval);
        const uint32_t beatSamples = (uint32_t)((float)((beatTicks_ > 0) ? beatTicks_ : kMeasureInterval) * samplesPerTick);
        const float gatePct = (float)((beat_->getGate() <= kSynthGateMax) ? (beat_->getGate() + 1) : (kSynthDefaultGate + 1)) * 0.05f;

        // ACCENT: louder and brighter
        if (beat_->getAccent()) {
            nt.level *= 1.4f;
            switch (eng) {
                case 5: nt.pAdd[1] = 0.15f; break;   // SHAPE
                case 6: nt.pAdd[1] = 0.20f; break;   // INDEX
                case 7: nt.pAdd[1] = 0.15f; break;   // DEPTH
                case 8: nt.pAdd[0] = 0.15f; break;   // FOLD
                case 9: nt.pAdd[1] = 0.20f; break;   // BRIGHT
                default: break;
            }
            for (uint8_t k = 0; k < 4; k++) {
                if (kSynthEngineLibrary[eng].param[k].type == SPT_PCT) nt.p[k] = clampf(nt.p[k] + nt.pAdd[k], 0.0f, 1.0f);
            }
        }
        nt.slide = beat_->getSlide();
        nt.holdSamples = nt.slide ? (beatSamples + 4410) : 0;  // the next beat comes after beatSamples

        // ARP: RATE notes of the CHORD (RANGE 1 / 2 octaves) in the beat, the same order as the SONG graph
        const uint8_t arp = (beat_->getArpType() < 5) ? beat_->getArpType() : 0;
        if (arp > 0) {
            int8_t pool[8];
            uint8_t poolSize = 0;
            const uint8_t chord = (beat_->getChord() < 6) ? beat_->getChord() : 0;
            for (uint8_t o = 0; o < (beat_->getRange() ? 2 : 1); o++) {
                for (uint8_t k = 0; (k < 4) && (kSynthChordSemis[chord][k] >= 0); k++) {
                    if (poolSize < 8) pool[poolSize++] = (int8_t)(kSynthChordSemis[chord][k] + (12 * o));
                }
            }
            const uint8_t count = kSynthArpRate[(beat_->getArpRate() < 5) ? beat_->getArpRate() : 0];
            uint32_t rnd = (beat_->getStartInterval() * 2654435761u) + 1u;  // RANDOM: fixed per beat
            for (uint8_t k = 0; k < count; k++) {
                int8_t s = 0;
                switch (arp) {
                    case 1: s = pool[k % poolSize]; break;
                    case 2: s = pool[poolSize - 1 - (k % poolSize)]; break;
                    case 3: {
                        const uint8_t period = (poolSize > 1) ? (uint8_t)((2 * poolSize) - 2) : 1;
                        const uint8_t q = k % period;
                        s = pool[(q < poolSize) ? q : (period - q)];
                    } break;
                    default:
                        rnd = (rnd * 1664525u) + 1013904223u;
                        s = pool[(rnd >> 24) % poolSize];
                        break;
                }
                nt.arpSemis[k] = s;
            }
            nt.arpCount = count;
            nt.stepSamples = beatSamples / count;
            nt.gateSamples = (uint32_t)((float)nt.stepSamples * gatePct);
        } else {
            nt.gateSamples = (uint32_t)((float)beatSamples * gatePct);
        }
        if (nt.gateSamples < 44) nt.gateSamples = 44;  // 1 ms
    }

    // publish (the audio interrupt copies it at the next block)
    const uint32_t primask = __get_PRIMASK();
    __disable_irq();
    memcpy(&synthNote[layerNum_], &nt, sizeof(SynthNote));
    synthNotePending[layerNum_] = true;
    __set_PRIMASK(primask);
}
