#ifndef __SYNTH_GRAPH_H
#define __SYNTH_GRAPH_H

// Drumboy SYNTH A / B panel (UI_REDESIGN.md "SYNTH A / SYNTH B"): a drawing model of the sound, not
// the DSP. A product kind of the shared panel renderer (common/panel); the view lives in View::product.

#include "panel/Graph.h"

namespace panel {

const uint8_t KIND_SYNTH = 8;

enum SynthEngine : uint8_t {
    SY_KICK = 0, SY_SNARE = 1, SY_TOM = 2, SY_HAT = 3, SY_CLAP = 4,          // DRUM
    SY_ANALOG = 5, SY_FM = 6, SY_AM = 7, SY_FOLD = 8, SY_PLUCK = 9          // MELODIC
};

struct SynthView {
    uint8_t engine;         // SynthEngine (kind = engine >= SY_ANALOG)
    float a, b, c, d;       // PCT 0..1, BIPCT -0.5..0.5, WAVE index, RATIO value, CENT value
    float noteHz;
    float attackMs;
    float decayMs;
    float level;            // 0..1
    uint16_t windowMs;      // DRUM: graph length (ms, from a fixed list); MELODIC: 0 = first 8 periods
};

inline SynthView& synthView(View& v) { return productView<SynthView>(v); }
inline const SynthView& synthView(const View& v) { return productView<SynthView>(v); }

class SynthGraph : public Graph {
   public:
    void axes(const View& v, Axes& a) const override;
    uint8_t info(const View& v, char items[kInfoItems][kInfoItemLen]) const override;
    bool needsReopen(const View& drawn, const View& v) const override;
    void begin(Composer& c, const View& v) const override;
    void column(Composer& c, const View& v, int16_t i) const override;
};

extern const SynthGraph synthGraph;

}  // namespace panel

#endif
