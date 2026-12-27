#include "ProductGraphs.h"

namespace panel {

namespace {

const GraphEntry kEntries[] = {
    {KIND_INST, &instGraph},
    {KIND_SYNTH, &synthGraph},
    {KIND_FILTER_IO, &filterIoGraph},
    {KIND_EQ_IO, &eqIoGraph},
    {KIND_EFFECT_IO, &effectIoGraph},
    {KIND_REVERB_IO, &reverbIoGraph},
    {KIND_MIXER_IO, &mixerIoGraph},
};

}  // namespace

const GraphList kProductGraphs = {kEntries, sizeof(kEntries) / sizeof(kEntries[0])};

}  // namespace panel
