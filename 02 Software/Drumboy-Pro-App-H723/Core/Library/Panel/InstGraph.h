#ifndef __INST_GRAPH_H
#define __INST_GRAPH_H

// Drumboy INST panel (sample layers): a product kind of the shared panel renderer (common/panel).
// Kept in namespace panel next to the shared kinds; the view lives in View::product.

#include "panel/Graph.h"

namespace panel {

const uint8_t KIND_INST = 7;

struct InstView {
    uint8_t hasSample;
    uint8_t reverse;        // DIRECTION BACK / PONG: waveform drawn reversed
    float level;            // 0..1
    float start;            // 0..1
    float end;              // 0..1
    float attack;           // fade-in, fraction of START-END (0 = OFF)
    float decay;            // fade-out at the end, fraction of START-END (0 = OFF)
    float lengthMs;         // START-END play time
    uint8_t peaks[60];      // sample peaks 0..30 (firmware graphData)
};

inline InstView& instView(View& v) { return productView<InstView>(v); }
inline const InstView& instView(const View& v) { return productView<InstView>(v); }

class InstGraph : public Graph {
   public:
    void axes(const View& v, Axes& a) const override;
    uint8_t info(const View& v, char items[kInfoItems][kInfoItemLen]) const override;
    void begin(Composer& c, const View& v) const override;
    void column(Composer& c, const View& v, int16_t i) const override;
};

extern const InstGraph instGraph;

}  // namespace panel

#endif
