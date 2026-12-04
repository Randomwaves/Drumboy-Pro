#include "InstGraph.h"

#include <stdio.h>

// Sample waveform as 1 px vertical bars every 3 px (2 px gap; +- peak around the center line), scaled by LEVEL.
// Inside START-END: WHITE with the ATTACK fade-in / DECAY fade-out (%); outside: GRAY_50, no envelope.
// DIRECTION BACK / PONG draws the waveform reversed. START and END: 9x9 nodes on the bar tops.

namespace panel {

const InstGraph instGraph;

namespace {

const int16_t kInstBarStep = 3;                       // 1 px bar + 2 px gap
const int16_t kInstBars = kGraphW / kInstBarStep + 1;  // 195

int16_t instBar(const InstView& in, int16_t k, bool& on) {
    float t = (float)k / (float)(kInstBars - 1);
    float tt = in.reverse ? (1.0f - t) : t;
    float pos = tt * 59.0f;
    int16_t p0 = (int16_t)pos;
    if (p0 > 58) p0 = 58;
    float fr = pos - (float)p0;
    float a = ((1.0f - fr) * (float)in.peaks[p0] + fr * (float)in.peaks[p0 + 1]) / 30.0f;
    if (a > 1.0f) a = 1.0f;
    // the x axis is play time: reversed, START-END of the sample is at 1-END .. 1-START
    const float s0 = in.reverse ? (1.0f - in.end) : in.start;
    const float s1 = in.reverse ? (1.0f - in.start) : in.end;
    on = (t >= s0) && (t <= s1);
    float e = 1.0f;
    if (on) {
        // fade-in over the first ATTACK fraction, fade-out over the last DECAY fraction
        float len = fmaxf(0.001f, s1 - s0);
        float u = (t - s0) / len;
        if ((in.attack > 0.0f) && (u < in.attack)) e = u / in.attack;
        if ((in.decay > 0.0f) && (u > 1.0f - in.decay)) e *= fmaxf(0.0f, (1.0f - u) / in.decay);
    }
    const float amp = (float)(kGraphY1 - kGraphCY);
    int16_t h = roundi(a * amp * in.level * e);
    return (h > (int16_t)amp) ? (int16_t)amp : h;
}

}  // namespace

void InstGraph::axes(const View& v, Axes& a) const {
    (void)v;
    addPercentGrid(a);
}

uint8_t InstGraph::info(const View& v, char items[kInfoItems][kInfoItemLen]) const {
    uint8_t n = 0;
    if (instView(v).hasSample) {
        snprintf(items[n++], kInfoItemLen, "%s", v.name1);  // instrument
        snprintf(items[n++], kInfoItemLen, "%s", v.name2);  // sample
        snprintf(items[n++], kInfoItemLen, "%d MS", (int)roundi(instView(v).lengthMs));
    } else {
        snprintf(items[n++], kInfoItemLen, "----");         // nothing loaded: a single dash field
    }
    return n;
}

void InstGraph::begin(Composer& c, const View& v) const {
    const InstView& in = instView(v);
    if (!in.hasSample) return;
    bool on;
    int16_t ks = roundi((in.reverse ? (1.0f - in.end) : in.start) * (float)(kInstBars - 1));
    int16_t ke = roundi((in.reverse ? (1.0f - in.start) : in.end) * (float)(kInstBars - 1));
    c.addNode(kGraphX0 + kInstBarStep * ks, kGraphCY - instBar(in, ks, on), kCyan);
    c.addNode(kGraphX0 + kInstBarStep * ke, kGraphCY - instBar(in, ke, on), kCyan);
}

void InstGraph::column(Composer& c, const View& v, int16_t i) const {
    c.grid(i);
    const InstView& in = instView(v);
    if (!in.hasSample || ((i % kInstBarStep) != 0)) return;
    bool on;
    int16_t h = instBar(in, i / kInstBarStep, on);
    c.rows(kGraphCY - h, kGraphCY + h, on ? kWhite : kGray50);
}

}  // namespace panel
