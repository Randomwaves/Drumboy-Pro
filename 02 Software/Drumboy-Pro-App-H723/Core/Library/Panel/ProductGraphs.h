#ifndef __PRODUCT_GRAPHS_H
#define __PRODUCT_GRAPHS_H

// Drumboy panel kinds added to the shared renderer: INST (sample waveform) and SYNTH A / B.
// Pass kProductGraphs to panel::Renderer.

#include "InstGraph.h"
#include "SynthGraph.h"
#include "panel/Panel.h"

namespace panel {

extern const GraphList kProductGraphs;

}  // namespace panel

#endif
