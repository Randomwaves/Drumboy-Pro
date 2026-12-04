#include "ProductGraphs.h"

namespace panel {

namespace {

const GraphEntry kEntries[] = {
    {KIND_INST, &instGraph},
    {KIND_SYNTH, &synthGraph},
};

}  // namespace

const GraphList kProductGraphs = {kEntries, sizeof(kEntries) / sizeof(kEntries[0])};

}  // namespace panel
