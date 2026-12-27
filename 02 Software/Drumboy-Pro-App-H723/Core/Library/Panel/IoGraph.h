#ifndef __IO_GRAPH_H
#define __IO_GRAPH_H

// FX panels as input / output (user 2026-12-19: IO replaces NOW on FILTER, EQ, EFFECT DELAY / CHORUS / FLANGER / PHASER
// and REVERB; MIXER too, user 2026-12-20; Drumboy Pro takes the same, user 2026-12-20). A test sound going in (GRAY_50)
// and what comes out (WHITE line, CYAN_DARK fill), computed once per value change and kept in a two-slot cache (old and
// new view of one update). Only the shared panel API is used. The same file is in Synthgirl MW and Drumboy Pro
// (Core/Library/Panel): change both, or move it to common/panel.

#include "panel/Graph.h"

namespace panel {

const uint8_t KIND_FILTER_IO = KIND_PRODUCT + 7;   // view: filterIoView
const uint8_t KIND_EQ_IO = KIND_PRODUCT + 8;       // view: View::eq
const uint8_t KIND_EFFECT_IO = KIND_PRODUCT + 9;   // view: View::effect, types FX_DELAY .. FX_PHASER
const uint8_t KIND_REVERB_IO = KIND_PRODUCT + 10;  // view: reverbIoView
const uint8_t KIND_MIXER_IO = KIND_PRODUCT + 11;   // view: mixerIoView

struct FilterIoView {
    uint8_t active;         // ACTIVE and a SOURCE
    uint8_t type;           // FilterShape
    uint8_t slope;          // 0 = 6 dB, 1 = 12 dB, 2 = 24 dB
    float fc;               // Hz
    float q;
    float mix;              // 0..1
    float drive;            // 0..1
};

struct ReverbIoView {
    uint8_t active;
    float size;             // 0..1
    float decay;            // 0..1
    float damping;          // 0..1
    float predelayMs;
    float mix;              // 0..1
    float surround;         // 0..1
    float lowCutHz;         // 0 = OFF (Drumboy REVERB LOW CUT)
};

struct MixerIoView {
    uint8_t mute;           // MASTER MUTE
    int8_t pan;             // -20 (L20) .. +20 (R20)
    float masterDb;         // MASTER gain, dB (-99 = off)
    float ceilDb;           // LIMITER ceiling, -10 .. 0 dB
    float gainL;            // PAN channel gains, linear
    float gainR;
};

inline FilterIoView& filterIoView(View& v) { return productView<FilterIoView>(v); }
inline const FilterIoView& filterIoView(const View& v) { return productView<FilterIoView>(v); }
inline ReverbIoView& reverbIoView(View& v) { return productView<ReverbIoView>(v); }
inline const ReverbIoView& reverbIoView(const View& v) { return productView<ReverbIoView>(v); }
inline MixerIoView& mixerIoView(View& v) { return productView<MixerIoView>(v); }
inline const MixerIoView& mixerIoView(const View& v) { return productView<MixerIoView>(v); }

class FilterIoGraph : public Graph {
   public:
    void axes(const View& v, Axes& a) const override;
    uint8_t info(const View& v, char items[kInfoItems][kInfoItemLen]) const override;
    void begin(Composer& c, const View& v) const override;
    void column(Composer& c, const View& v, int16_t i) const override;
};

class EqIoGraph : public Graph {
   public:
    void axes(const View& v, Axes& a) const override;
    uint8_t info(const View& v, char items[kInfoItems][kInfoItemLen]) const override;
    void begin(Composer& c, const View& v) const override;
    void column(Composer& c, const View& v, int16_t i) const override;
};

class EffectIoGraph : public Graph {
   public:
    void axes(const View& v, Axes& a) const override;
    uint8_t info(const View& v, char items[kInfoItems][kInfoItemLen]) const override;
    bool needsReopen(const View& drawn, const View& v) const override;
    void begin(Composer& c, const View& v) const override;
    void column(Composer& c, const View& v, int16_t i) const override;
};

class ReverbIoGraph : public Graph {
   public:
    void axes(const View& v, Axes& a) const override;
    uint8_t info(const View& v, char items[kInfoItems][kInfoItemLen]) const override;
    void begin(Composer& c, const View& v) const override;
    void column(Composer& c, const View& v, int16_t i) const override;
};

extern const FilterIoGraph filterIoGraph;
extern const EqIoGraph eqIoGraph;
extern const EffectIoGraph effectIoGraph;
class MixerIoGraph : public Graph {
   public:
    void axes(const View& v, Axes& a) const override;
    uint8_t info(const View& v, char items[kInfoItems][kInfoItemLen]) const override;
    void begin(Composer& c, const View& v) const override;
    void column(Composer& c, const View& v, int16_t i) const override;
};

extern const ReverbIoGraph reverbIoGraph;
extern const MixerIoGraph mixerIoGraph;

}  // namespace panel

#endif
